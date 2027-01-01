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
#include <fstream>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#ifdef emit
#define NATRON_MTLXCYCLESBACKEND_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_MTLXCYCLESBACKEND_TEST_RESTORE_EMIT
#undef NATRON_MTLXCYCLESBACKEND_TEST_RESTORE_EMIT
#define emit
#endif

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesColour.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesMath.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/ViewIdx.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {
const int kSize = 32;
const char* const kCamera = "/World/Cam";

const char* const kStage = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n\n"
                           "def Xform \"World\"\n{\n"
                           "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n        float horizontalAperture = 36\n"
                           "        float verticalAperture = 36\n        float2 clippingRange = (0.1, 100)\n"
                           "        double3 xformOp:translate = (0, 0, 6)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def Sphere \"Ball\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                           "        double radius = 1.5\n        rel material:binding = </MaterialX/Materials/Mat>\n    }\n}\n\n"
                           "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";

// What a case feeds the test node and where its result goes.
struct Family {
    std::string name;
    std::string nodes;
    std::string output;
    float expected[3];
    bool colour;
};

std::string
attr(const char* name,
     const char* type,
     const std::string& value)
{
    return std::string("    <input name=\"") + name + "\" type=\"" + type + "\" value=\"" + value + "\" />\n";
}

std::string
op(const char* category,
   const char* type,
   const std::string& inputs)
{
    return std::string("  <") + category + " name=\"N\" type=\"" + type + "\">\n" + inputs + "  </" + category + ">\n";
}

// A constant node, so an operand reaches the node under test as a connection and is not folded.
std::string
constantNode(const char* name,
             const char* type,
             const std::string& value)
{
    return std::string("  <constant name=\"") + name + "\" type=\"" + type + "\">\n" + attr("value", type, value) + "  </constant>\n";
}

std::string
link(const char* name,
     const char* type,
     const char* node)
{
    return std::string("    <input name=\"") + name + "\" type=\"" + type + "\" nodename=\"" + node + "\" />\n";
}

// An emission-only surface: the node's float drives the emission weight over a white colour, or its
// colour drives the emission colour at weight 1, so a pixel reads the value straight back.
std::string
emissionDocument(const Family& family)
{
    std::string surface = "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n"
                          "    <input name=\"base\" type=\"float\" value=\"0\" />\n"
                          "    <input name=\"specular\" type=\"float\" value=\"0\" />\n";
    if (family.colour) {
        surface += "    <input name=\"emission\" type=\"float\" value=\"1\" />\n" + link("emission_color", "color3", "N");
    } else {
        surface += link("emission", "float", "N") + "    <input name=\"emission_color\" type=\"color3\" value=\"1, 1, 1\" />\n";
    }
    surface += "  </standard_surface>\n";

    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n" + family.nodes + surface
        + "  <surfacematerial name=\"Mat\" type=\"material\">\n"
          "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
          "  </surfacematerial>\n</materialx>\n";
}

const char* const kMatrixIdentityShift = "1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.1, 0.2, 0.3, 1";

std::vector<Family>
families()
{
    const float pi4 = 0.7853981634f;
    return {
        { "add", op("add", "float", attr("in1", "float", "0.25") + attr("in2", "float", "0.5")), "float", { 0.75f, 0.75f, 0.75f }, false },
        { "subtract", op("subtract", "float", attr("in1", "float", "0.75") + attr("in2", "float", "0.25")), "float", { 0.5f, 0.5f, 0.5f }, false },
        { "divide", op("divide", "float", attr("in1", "float", "0.5") + attr("in2", "float", "2")), "float", { 0.25f, 0.25f, 0.25f }, false },
        { "modulo", op("modulo", "float", attr("in1", "float", "1.3") + attr("in2", "float", "0.5")), "float", { 0.3f, 0.3f, 0.3f }, false },
        { "power", op("power", "float", attr("in1", "float", "0.5") + attr("in2", "float", "2")), "float", { 0.25f, 0.25f, 0.25f }, false },
        { "absval", op("absval", "float", attr("in", "float", "-0.4")), "float", { 0.4f, 0.4f, 0.4f }, false },
        { "fract", op("fract", "float", attr("in", "float", "1.25")), "float", { 0.25f, 0.25f, 0.25f }, false },
        { "sin", op("sin", "float", attr("in", "float", "0.5")), "float", { std::sin(0.5f), std::sin(0.5f), std::sin(0.5f) }, false },
        { "cos", op("cos", "float", attr("in", "float", "0.5")), "float", { std::cos(0.5f), std::cos(0.5f), std::cos(0.5f) }, false },
        { "sqrt", op("sqrt", "float", attr("in", "float", "0.25")), "float", { 0.5f, 0.5f, 0.5f }, false },
        { "ln", op("ln", "float", attr("in", "float", "2")), "float", { std::log(2.f), std::log(2.f), std::log(2.f) }, false },
        { "exp", op("exp", "float", attr("in", "float", "0.5")), "float", { std::exp(0.5f), std::exp(0.5f), std::exp(0.5f) }, false },
        { "atan2", op("atan2", "float", attr("iny", "float", "1") + attr("inx", "float", "1")), "float", { pi4, pi4, pi4 }, false },
        { "clamp", op("clamp", "float", attr("in", "float", "1.5") + attr("low", "float", "0") + attr("high", "float", "0.8")), "float", { 0.8f, 0.8f, 0.8f }, false },
        { "invert", op("invert", "float", attr("in", "float", "0.25")), "float", { 0.75f, 0.75f, 0.75f }, false },
        { "smoothstep", op("smoothstep", "float", attr("in", "float", "0.25") + attr("low", "float", "0") + attr("high", "float", "1")), "float", { 0.15625f, 0.15625f, 0.15625f }, false },
        { "smoothstep inverted range below", op("smoothstep", "float", attr("in", "float", "0.25") + attr("low", "float", "0.6") + attr("high", "float", "0.3")), "float", { 0.f, 0.f, 0.f }, false },
        { "smoothstep inverted range above", op("smoothstep", "float", attr("in", "float", "0.45") + attr("low", "float", "0.6") + attr("high", "float", "0.3")), "float", { 1.f, 1.f, 1.f }, false },
        { "add color3", op("add", "color3", attr("in1", "color3", "0.1, 0.2, 0.3") + attr("in2", "color3", "0.2, 0.2, 0.2")), "color3", { 0.3f, 0.4f, 0.5f }, true },
        { "multiply color3 by float", op("multiply", "color3", attr("in1", "color3", "0.2, 0.4, 0.6") + attr("in2", "float", "0.5")), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "modulo color3", op("modulo", "color3", attr("in1", "color3", "1.3, -0.2, 0.7") + attr("in2", "float", "0.5")), "color3", { 0.3f, 0.3f, 0.2f }, true },
        { "power color3", op("power", "color3", attr("in1", "color3", "0.5, 0.25, 1") + attr("in2", "color3", "2, 2, 2")), "color3", { 0.25f, 0.0625f, 1.f }, true },
        { "clamp color3", op("clamp", "color3", attr("in", "color3", "-0.5, 0.5, 1.5") + attr("low", "float", "0.1") + attr("high", "float", "0.9")), "color3", { 0.1f, 0.5f, 0.9f }, true },
        { "invert color3", op("invert", "color3", attr("in", "color3", "0.25, 0.5, 1")), "color3", { 0.75f, 0.5f, 0.f }, true },
        { "ifgreater float constants", op("ifgreater", "float", attr("value1", "float", "2") + attr("value2", "float", "1") + attr("in1", "float", "0.8") + attr("in2", "float", "0.2")), "float", { 0.8f, 0.8f, 0.8f }, false },
        { "ifgreater float connected",
          constantNode("A", "float", "0.5") + op("ifgreater", "float", link("value1", "float", "A") + attr("value2", "float", "1") + attr("in1", "float", "0.8") + attr("in2", "float", "0.2")),
          "float",
          { 0.2f, 0.2f, 0.2f },
          false },
        { "ifgreatereq float connected",
          constantNode("A", "float", "1") + op("ifgreatereq", "float", link("value1", "float", "A") + attr("value2", "float", "1") + attr("in1", "float", "0.8") + attr("in2", "float", "0.2")),
          "float",
          { 0.8f, 0.8f, 0.8f },
          false },
        { "ifequal color3 connected",
          constantNode("A", "float", "1") + op("ifequal", "color3", link("value1", "float", "A") + attr("value2", "float", "1") + attr("in1", "color3", "0.1, 0.2, 0.3") + attr("in2", "color3", "0.9, 0.9, 0.9")),
          "color3",
          { 0.1f, 0.2f, 0.3f },
          true },
        { "switch float constant which", op("switch", "float", attr("in1", "float", "0.1") + attr("in2", "float", "0.2") + attr("in3", "float", "0.3") + attr("which", "float", "2")), "float", { 0.3f, 0.3f, 0.3f }, false },
        { "switch float connected which",
          constantNode("A", "float", "1") + op("switch", "float", attr("in1", "float", "0.1") + attr("in2", "float", "0.2") + attr("in3", "float", "0.3") + link("which", "float", "A")),
          "float",
          { 0.2f, 0.2f, 0.2f },
          false },
        { "switch color3 connected which",
          constantNode("A", "float", "0") + op("switch", "color3", attr("in1", "color3", "0.1, 0.2, 0.3") + attr("in2", "color3", "0.9, 0.9, 0.9") + link("which", "float", "A")),
          "color3",
          { 0.1f, 0.2f, 0.3f },
          true },
        { "magnitude vector3",
          constantNode("V", "vector3", "0.3, 0.4, 0") + "  <magnitude name=\"N\" type=\"float\">\n" + link("in", "vector3", "V") + "  </magnitude>\n",
          "float",
          { 0.5f, 0.5f, 0.5f },
          false },
        { "dotproduct vector3",
          constantNode("V", "vector3", "0.5, 0.25, 1") + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "V") + attr("in2", "vector3", "1, 2, 3") + "  </dotproduct>\n",
          "float",
          { 4.f, 4.f, 4.f },
          false },
        { "normalize vector3",
          constantNode("V", "vector3", "3, 4, 0") + "  <normalize name=\"Unit\" type=\"vector3\">\n" + link("in", "vector3", "V") + "  </normalize>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "Unit") + attr("in2", "vector3", "1, 0, 0") + "  </dotproduct>\n",
          "float",
          { 0.6f, 0.6f, 0.6f },
          false },
        { "crossproduct vector3",
          constantNode("V", "vector3", "1, 0, 0") + "  <crossproduct name=\"Cross\" type=\"vector3\">\n" + link("in1", "vector3", "V") + attr("in2", "vector3", "0, 1, 0") + "  </crossproduct>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "Cross") + attr("in2", "vector3", "0.25, 0.5, 0.75") + "  </dotproduct>\n",
          "float",
          { 0.75f, 0.75f, 0.75f },
          false },
        // MaterialX rotates a positive amount clockwise, as its reference implementation does.
        { "rotate2d vector2",
          constantNode("V", "vector2", "1, 0") + "  <rotate2d name=\"Turned\" type=\"vector2\">\n" + link("in", "vector2", "V") + attr("amount", "float", "90") + "  </rotate2d>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector2", "Turned") + attr("in2", "vector2", "0.25, 0.5") + "  </dotproduct>\n",
          "float",
          { -0.5f, -0.5f, -0.5f },
          false },
        { "rotate3d vector3",
          constantNode("V", "vector3", "1, 0, 0") + "  <rotate3d name=\"Turned\" type=\"vector3\">\n" + link("in", "vector3", "V") + attr("amount", "float", "90") + attr("axis", "vector3", "0, 0, 1") + "  </rotate3d>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "Turned") + attr("in2", "vector3", "0.25, 0.5, 0.75") + "  </dotproduct>\n",
          "float",
          { -0.5f, -0.5f, -0.5f },
          false },
        { "transformmatrix vector3 with M4",
          constantNode("V", "vector3", "0.25, 0.5, 0.75") + "  <transformmatrix name=\"Moved\" type=\"vector3\">\n" + link("in", "vector3", "V") + attr("mat", "matrix44", kMatrixIdentityShift) + "  </transformmatrix>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "Moved") + attr("in2", "vector3", "1, 1, 1") + "  </dotproduct>\n",
          "float",
          { 2.1f, 2.1f, 2.1f },
          false },
        { "transformvector between equal spaces",
          constantNode("V", "vector3", "0.25, 0.5, 0.75") + "  <transformvector name=\"Same\" type=\"vector3\">\n" + link("in", "vector3", "V") + attr("fromspace", "string", "world") + attr("tospace", "string", "world") + "  </transformvector>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "Same") + attr("in2", "vector3", "1, 1, 1") + "  </dotproduct>\n",
          "float",
          { 1.5f, 1.5f, 1.5f },
          false },
    };
}

HdMaterialNetwork2
networkOf(const std::string& nodeDef,
          const std::map<std::string, VtValue>& values,
          const std::string& surfaceInput = "emission")
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 surface;
    surface.nodeTypeId = TfToken("ND_standard_surface_surfaceshader");
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken(nodeDef);
    for (const auto& value : values) {
        node.parameters[TfToken(value.first)] = value.second;
    }
    network.nodes[SdfPath("/Mat/N")] = node;
    std::string output = "out";
    const MaterialX::NodeDefPtr definition = MtlxLibrary::standard().document()->getNodeDef(nodeDef);
    if (definition && !definition->getActiveOutputs().empty()) {
        output = definition->getActiveOutputs().front()->getName();
    }
    surface.inputConnections[TfToken(surfaceInput)] = { HdMaterialConnection2 { SdfPath("/Mat/N"), TfToken(output) } };
    network.nodes[SdfPath("/Mat/Surface")] = surface;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Surface"), TfToken("out") };

    return network;
}

MtlxTranslation
translate(const std::string& nodeDef,
          const std::map<std::string, VtValue>& values,
          const std::string& surfaceInput = "emission")
{
    HdMaterialNetwork2 network = networkOf(nodeDef, values, surfaceInput);
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);

    return MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
}

int
countNodes(const MtlxTranslation& translation,
           const std::string& nodeDef)
{
    int count = 0;
    for (const auto& node : translation.network.nodes) {
        count += node.second.nodeDef == nodeDef ? 1 : 0;
    }

    return count;
}

std::string
describe(const MtlxTranslation& translation)
{
    std::string text;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        text += u.node + ' ' + u.nodeDef + ' ' + u.detail + '\n';
    }

    return text;
}

// A node under a name of its own, for chains whose last node is called N.
std::string
named(const char* name,
      const char* category,
      const char* type,
      const std::string& inputs)
{
    return std::string("  <") + category + " name=\"" + name + "\" type=\"" + type + "\">\n" + inputs + "  </" + category + ">\n";
}

// The three colour channels of a color4 node, as the colour result of the test node N.
std::string
colourOf(const char* node)
{
    return named("N", "convert", "color3", link("in", "color4", node));
}

// One channel of a node, as the float result of the test node N.
std::string
channelOf(const char* node,
          const char* type,
          int index)
{
    return named("N", "extract", "float", link("in", type, node) + attr("index", "integer", std::to_string(index)));
}

float
lumaOf(float r,
       float g,
       float b)
{
    return r * 0.2722287f + g * 0.6740818f + b * 0.0536895f;
}

std::vector<Family>
colourFamilies()
{
    const float luma = lumaOf(0.5f, 0.25f, 0.75f);
    const std::string fg4 = "0.5, 0.25, 0.125, 0.5";
    const std::string bg4 = "0.2, 0.4, 0.6, 0.75";
    const std::string lin = "0.5, 0.5, 0.5";
    const float linear = std::pow((0.5f + 0.055f) / 1.055f, 2.4f);
    const auto blend = [](const char* category, const char* type, const std::string& fg, const std::string& bg, const std::string& mix) {
        return op(category, type, attr("fg", type, fg) + attr("bg", type, bg) + attr("mix", "float", mix));
    };
    const auto composite = [&](const char* category) {
        return named("C", category, "color4", attr("fg", "color4", fg4) + attr("bg", "color4", bg4) + attr("mix", "float", "1"));
    };
    return {
        { "combine3 color3", op("combine3", "color3", attr("in1", "float", "0.1") + attr("in2", "float", "0.2") + attr("in3", "float", "0.3")), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "combine3 color3 connected", constantNode("A", "float", "0.2") + op("combine3", "color3", attr("in1", "float", "0.1") + link("in2", "float", "A") + attr("in3", "float", "0.3")), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "extract color3", op("extract", "float", attr("in", "color3", "0.1, 0.2, 0.3") + attr("index", "integer", "1")), "float", { 0.2f, 0.2f, 0.2f }, false },
        { "combine2 color4CF colour", named("C", "combine2", "color4", attr("in1", "color3", "0.1, 0.2, 0.3") + attr("in2", "float", "0.5")) + colourOf("C"), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "combine2 color4CF alpha", named("C", "combine2", "color4", attr("in1", "color3", "0.1, 0.2, 0.3") + attr("in2", "float", "0.5")) + channelOf("C", "color4", 3), "float", { 0.5f, 0.5f, 0.5f }, false },
        { "combine4 vector4 third", named("C", "combine4", "vector4", attr("in1", "float", "0.1") + attr("in2", "float", "0.2") + attr("in3", "float", "0.3") + attr("in4", "float", "0.4")) + channelOf("C", "vector4", 2), "float", { 0.3f, 0.3f, 0.3f }, false },
        { "combine2 vector4VV last", named("C", "combine2", "vector4", attr("in1", "vector2", "0.1, 0.2") + attr("in2", "vector2", "0.3, 0.4")) + channelOf("C", "vector4", 3), "float", { 0.4f, 0.4f, 0.4f }, false },
        { "add color4 through a split value", named("C", "add", "color4", attr("in1", "color4", fg4) + attr("in2", "color4", bg4)) + channelOf("C", "color4", 3), "float", { 1.25f, 1.25f, 1.25f }, false },
        { "multiply vector4 by float", named("C", "multiply", "vector4", attr("in1", "vector4", fg4) + attr("in2", "float", "2")) + channelOf("C", "vector4", 3), "float", { 1.f, 1.f, 1.f }, false },
        { "dot color3", op("dot", "color3", attr("in", "color3", "0.1, 0.2, 0.3")), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "mix float", blend("mix", "float", "0.6", "0.2", "0.25"), "float", { 0.3f, 0.3f, 0.3f }, false },
        { "mix color3 by color3", op("mix", "color3", attr("fg", "color3", "0.6, 0.8, 1") + attr("bg", "color3", "0.2, 0.4, 0.6") + attr("mix", "color3", "0, 0.5, 1")), "color3", { 0.2f, 0.6f, 1.f }, true },
        { "mix color4 alpha", named("C", "mix", "color4", attr("fg", "color4", fg4) + attr("bg", "color4", bg4) + attr("mix", "float", "0.5")) + channelOf("C", "color4", 3), "float", { 0.625f, 0.625f, 0.625f }, false },
        { "remap float", op("remap", "float", attr("in", "float", "0.5") + attr("inlow", "float", "0") + attr("inhigh", "float", "1") + attr("outlow", "float", "1") + attr("outhigh", "float", "3")), "float", { 2.f, 2.f, 2.f }, false },
        { "remap color3 with float bounds", op("remap", "color3", attr("in", "color3", "0.25, 0.5, 0.75") + attr("inlow", "float", "0") + attr("inhigh", "float", "1") + attr("outlow", "float", "0") + attr("outhigh", "float", "2")), "color3", { 0.5f, 1.f, 1.5f }, true },
        { "luminance color3", op("luminance", "color3", attr("in", "color3", "0.5, 0.25, 0.75")), "color3", { luma, luma, luma }, true },
        { "rgbtohsv color3", op("rgbtohsv", "color3", attr("in", "color3", "0.5, 0.25, 0.75")), "color3", { 0.75f, 2.f / 3.f, 0.75f }, true },
        { "hsvtorgb color3", op("hsvtorgb", "color3", attr("in", "color3", "0.75, 0.5, 0.8")), "color3", { 0.6f, 0.4f, 0.8f }, true },
        { "premult color4", named("C", "premult", "color4", attr("in", "color4", "0.5, 0.25, 1, 0.5")) + colourOf("C"), "color3", { 0.25f, 0.125f, 0.5f }, true },
        { "unpremult color4", named("C", "unpremult", "color4", attr("in", "color4", "0.25, 0.125, 0.5, 0.5")) + colourOf("C"), "color3", { 0.5f, 0.25f, 1.f }, true },
        { "plus color3", blend("plus", "color3", "0.1, 0.2, 0.3", "0.4, 0.4, 0.4", "0.5"), "color3", { 0.45f, 0.5f, 0.55f }, true },
        { "minus color3", blend("minus", "color3", "0.1, 0.2, 0.3", "0.4, 0.4, 0.4", "0.5"), "color3", { 0.35f, 0.3f, 0.25f }, true },
        { "difference float", blend("difference", "float", "0.2", "0.5", "1"), "float", { 0.3f, 0.3f, 0.3f }, false },
        { "screen float", blend("screen", "float", "0.5", "0.5", "1"), "float", { 0.75f, 0.75f, 0.75f }, false },
        { "ramptb float reads the top value at the top", op("ramptb", "float", attr("valuet", "float", "1") + attr("valueb", "float", "0") + attr("texcoord", "vector2", "0.5, 0.25")), "float", { 0.25f, 0.25f, 0.25f }, false },
        { "ramplr color3 reads the right value at the right", op("ramplr", "color3", attr("valuel", "color3", "0, 0, 0") + attr("valuer", "color3", "1, 0.5, 0.25") + attr("texcoord", "vector2", "0.25, 0.5")), "color3", { 0.25f, 0.125f, 0.0625f }, true },
        { "splittb float above the centre", op("splittb", "float", attr("valuet", "float", "1") + attr("valueb", "float", "0") + attr("center", "float", "0.5") + attr("texcoord", "vector2", "0.5, 0.75")), "float", { 1.f, 1.f, 1.f }, false },
        { "splittb float below the centre", op("splittb", "float", attr("valuet", "float", "1") + attr("valueb", "float", "0") + attr("center", "float", "0.5") + attr("texcoord", "vector2", "0.5, 0.25")), "float", { 0.f, 0.f, 0.f }, false },
        { "splitlr float right of the centre", op("splitlr", "float", attr("valuel", "float", "0") + attr("valuer", "float", "1") + attr("center", "float", "0.5") + attr("texcoord", "vector2", "0.75, 0.5")), "float", { 1.f, 1.f, 1.f }, false },
        { "constant color3 through a connection", constantNode("A", "color3", "0.1, 0.2, 0.3") + op("constant", "color3", link("value", "color3", "A")), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "burn float", blend("burn", "float", "0.5", "0.75", "1"), "float", { 0.5f, 0.5f, 0.5f }, false },
        { "burn float below the epsilon", blend("burn", "float", "0", "0.75", "1"), "float", { 0.f, 0.f, 0.f }, false },
        { "dodge float", blend("dodge", "float", "0.5", "0.25", "1"), "float", { 0.5f, 0.5f, 0.5f }, false },
        { "dodge color3", blend("dodge", "color3", "0.5, 0.5, 0.5", "0.25, 0.1, 0.4", "1"), "color3", { 0.5f, 0.2f, 0.8f }, true },
        { "inside float", op("inside", "float", attr("in", "float", "0.8") + attr("mask", "float", "0.25")), "float", { 0.2f, 0.2f, 0.2f }, false },
        { "outside color3", op("outside", "color3", attr("in", "color3", "0.4, 0.8, 0.2") + attr("mask", "float", "0.5")), "color3", { 0.2f, 0.4f, 0.1f }, true },
        { "over colour", composite("over") + colourOf("C"), "color3", { 0.6f, 0.45f, 0.425f }, true },
        { "over alpha", composite("over") + channelOf("C", "color4", 3), "float", { 0.5f + 0.75f * 0.5f, 0.5f + 0.75f * 0.5f, 0.5f + 0.75f * 0.5f }, false },
        { "in colour", composite("in") + colourOf("C"), "color3", { 0.375f, 0.1875f, 0.09375f }, true },
        { "out colour", composite("out") + colourOf("C"), "color3", { 0.125f, 0.0625f, 0.03125f }, true },
        { "mask colour", composite("mask") + colourOf("C"), "color3", { 0.1f, 0.2f, 0.3f }, true },
        { "matte colour", composite("matte") + colourOf("C"), "color3", { 0.35f, 0.325f, 0.3625f }, true },
        { "disjointover colour", composite("disjointover") + colourOf("C"), "color3", { 0.5f + 0.2f * (0.5f / 0.75f), 0.25f + 0.4f * (0.5f / 0.75f), 0.125f + 0.6f * (0.5f / 0.75f) }, true },
        { "disjointover alpha", composite("disjointover") + channelOf("C", "color4", 3), "float", { 1.f, 1.f, 1.f }, false },
        { "contrast color3", op("contrast", "color3", attr("in", "color3", "0.2, 0.5, 0.8") + attr("amount", "color3", "0.5, 0.5, 0.5") + attr("pivot", "color3", lin)), "color3", { 0.35f, 0.5f, 0.65f }, true },
        { "saturate color3 to grey", op("saturate", "color3", attr("in", "color3", "0.5, 0.25, 0.75") + attr("amount", "float", "0")), "color3", { luma, luma, luma }, true },
        { "smoothstep color3", op("smoothstep", "color3", attr("in", "color3", "0.25, 0.25, 0.25") + attr("low", "color3", "0, 0, 0") + attr("high", "color3", "1, 1, 1")), "color3", { 0.15625f, 0.15625f, 0.15625f }, true },
        { "srgb texture to linear", op("srgb_texture_to_lin_rec709", "color3", attr("in", "color3", lin)), "color3", { linear, linear, linear }, true },
    };
}

// Two nodes in a row: A feeds the input of B, which feeds the emission.
HdMaterialNetwork2
chainOf(const std::string& nodeDefA,
        const std::map<std::string, VtValue>& valuesA,
        const std::string& nodeDefB,
        const std::string& input)
{
    HdMaterialNetwork2 network = networkOf(nodeDefB, {});
    HdMaterialNode2 first;
    first.nodeTypeId = TfToken(nodeDefA);
    for (const auto& value : valuesA) {
        first.parameters[TfToken(value.first)] = value.second;
    }
    network.nodes[SdfPath("/Mat/A")] = first;
    network.nodes[SdfPath("/Mat/N")].inputConnections[TfToken(input)] = { HdMaterialConnection2 { SdfPath("/Mat/A"), TfToken("out") } };

    return network;
}

MtlxTranslation
translateChain(const std::string& nodeDefA,
               const std::map<std::string, VtValue>& valuesA,
               const std::string& nodeDefB,
               const std::string& input)
{
    HdMaterialNetwork2 network = chainOf(nodeDefA, valuesA, nodeDefB, input);
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);

    return MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
}

const std::set<std::string>&
familyCategories()
{
    static const std::set<std::string> names = {
        "add", "subtract", "multiply", "divide", "modulo", "power", "min", "max", "absval", "floor", "ceil", "round",
        "sign", "fract", "sin", "cos", "tan", "asin", "acos", "atan2", "sqrt", "ln", "exp", "clamp", "invert",
        "smoothstep", "normalize", "magnitude", "dotproduct", "crossproduct", "rotate2d", "rotate3d",
        "transformpoint", "transformvector", "transformnormal", "transformmatrix", "determinant", "invertmatrix",
        "transpose", "creatematrix", "ifgreater", "ifgreatereq", "ifequal", "switch", "and", "or", "not"
    };
    return names;
}
} // anon namespace

TEST(MtlxCyclesMath, EveryMathNodeDefIsMappedOrListedUnsupported)
{
    std::set<std::string> unsupported;
    for (const MtlxCyclesMathUnsupported& entry : mtlxCyclesMathUnsupported()) {
        EXPECT_FALSE(entry.reason.empty()) << entry.nodeDef;
        unsupported.insert(entry.nodeDef);
    }
    const std::shared_ptr<const MtlxBackend> backend = mtlxCyclesBackend();
    int mapped = 0;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string category = nodeDef->getNodeString();
        if (!familyCategories().count(category) || !nodeDef->getNamespace().empty()) {
            continue;
        }
        if (category != "switch" && MtlxLibrary::graphImplementation(nodeDef)) {
            continue;
        }
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        const bool isMapped = backend->mapping(name) != nullptr;
        EXPECT_NE(isMapped, unsupported.count(name) != 0) << name << (isMapped ? " is mapped and listed unsupported" : " is neither mapped nor listed unsupported");
        mapped += isMapped ? 1 : 0;
    }
    EXPECT_GT(mapped, 50);
}

TEST(MtlxCyclesMath, MatrixNodesAreUnsupportedExceptTheConstantTransforms)
{
    std::set<std::string> unsupported;
    for (const MtlxCyclesMathUnsupported& entry : mtlxCyclesMathUnsupported()) {
        unsupported.insert(entry.nodeDef);
    }
    for (const char* name : { "ND_determinant_matrix33", "ND_invertmatrix_matrix44", "ND_transpose_matrix33", "ND_creatematrix_vector3_matrix33" }) {
        EXPECT_EQ(1u, unsupported.count(name)) << name;
    }
    const std::shared_ptr<const MtlxBackend> backend = mtlxCyclesBackend();
    for (const char* name : { "ND_transformmatrix_vector3", "ND_transformmatrix_vector3M4", "ND_transformmatrix_vector2M3", "ND_transformvector_vector3", "ND_transformpoint_vector3", "ND_transformnormal_vector3" }) {
        EXPECT_TRUE(backend->mapping(name) != nullptr) << name;
    }
}

TEST(MtlxCyclesMath, WideVariantsAreMappedAndOnlyMatrixNodesAreUnsupported)
{
    const std::shared_ptr<const MtlxBackend> backend = mtlxCyclesBackend();
    for (const char* name : { "ND_add_color4", "ND_multiply_vector4FA", "ND_normalize_vector4", "ND_magnitude_vector4", "ND_dotproduct_vector4", "ND_clamp_color4", "ND_ifgreater_color4", "ND_switch_vector4", "ND_transformmatrix_vector4" }) {
        EXPECT_TRUE(backend->mapping(name) != nullptr) << name;
    }
    for (const MtlxCyclesMathUnsupported& entry : mtlxCyclesMathUnsupported()) {
        EXPECT_EQ(std::string::npos, entry.nodeDef.find("color4")) << entry.nodeDef;
        EXPECT_EQ(std::string::npos, entry.nodeDef.find("vector4_vector4")) << entry.nodeDef;
    }
}

TEST(MtlxCyclesMath, WideValueFlowsThroughTwoExpandedNodesAsTwoConnections)
{
    const std::map<std::string, VtValue> wide = { { "in1", VtValue(GfVec4f(0.5f, 0.25f, 0.125f, 0.5f)) }, { "in2", VtValue(GfVec4f(0.2f, 0.4f, 0.6f, 0.75f)) } };
    const MtlxTranslation translation = translateChain("ND_add_color4", wide, "ND_extract_color4", "in");
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countNodes(translation, "cycles_vector_math"));
    EXPECT_GE(countNodes(translation, "cycles_math"), 1);
}

TEST(MtlxCyclesMath, WideValueIsUntranslatableAtASingleConnectionTerminal)
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken("ND_add_color4");
    node.parameters[TfToken("in1")] = VtValue(GfVec4f(0.5f, 0.25f, 0.125f, 0.5f));
    node.parameters[TfToken("in2")] = VtValue(GfVec4f(0.2f, 0.4f, 0.6f, 0.75f));
    network.nodes[SdfPath("/Mat/N")] = node;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/N"), TfToken("out") };
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    const MtlxTranslation translation = MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
    EXPECT_FALSE(translation.translated());
}

TEST(MtlxCyclesMath, BinaryFloatMathBecomesOneMathNode)
{
    const MtlxTranslation translation = translate("ND_add_float", { { "in1", VtValue(0.25f) }, { "in2", VtValue(0.5f) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countNodes(translation, "cycles_math"));
    EXPECT_EQ(0, countNodes(translation, "cycles_vector_math"));
}

TEST(MtlxCyclesMath, VectorMathBecomesOneVectorMathNode)
{
    const MtlxTranslation translation = translate("ND_magnitude_vector3", { { "in", VtValue(GfVec3f(0.3f, 0.4f, 0.f)) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countNodes(translation, "cycles_vector_math"));
}

TEST(MtlxCyclesMath, ColourModuloRunsPerComponent)
{
    const MtlxTranslation translation = translate("ND_modulo_color3", { { "in1", VtValue(GfVec3f(1.3f, 0.2f, 0.7f)) }, { "in2", VtValue(GfVec3f(0.5f, 0.5f, 0.5f)) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(3, countNodes(translation, "cycles_math"));
    EXPECT_EQ(0, countNodes(translation, "cycles_vector_math"));
}

TEST(MtlxCyclesMath, ConstantConditionalFoldsToTheChosenOperand)
{
    const MtlxTranslation translation = translate("ND_ifgreater_float", { { "value1", VtValue(2.f) }, { "value2", VtValue(1.f) }, { "in1", VtValue(0.8f) }, { "in2", VtValue(0.2f) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "cycles_math"));
}

TEST(MtlxCyclesMath, LogicalNodesAndXorTranslate)
{
    for (const char* nodeDef : { "ND_logical_and", "ND_logical_or", "ND_logical_xor" }) {
        const MtlxTranslation translation = translate(nodeDef, { { "in1", VtValue(true) }, { "in2", VtValue(false) } });
        EXPECT_TRUE(translation.translated()) << nodeDef << "\n"
                                              << describe(translation);
        if (std::string(nodeDef) != "ND_logical_xor") {
            EXPECT_EQ(0, countNodes(translation, "cycles_math")) << nodeDef;
        } else {
            EXPECT_EQ(3, countNodes(translation, "cycles_math")) << nodeDef;
        }
    }
    const MtlxTranslation negated = translate("ND_logical_not", { { "in", VtValue(false) } });
    EXPECT_TRUE(negated.translated()) << describe(negated);
}

TEST(MtlxCyclesMath, ConstantSwitchFoldsToTheChosenInput)
{
    const MtlxTranslation translation = translate("ND_switch_float", { { "in1", VtValue(0.1f) }, { "in2", VtValue(0.2f) }, { "which", VtValue(1.f) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "cycles_math"));
}

TEST(MtlxCyclesMath, ConstantMatrixTransformUsesVectorMath)
{
    const GfMatrix4d shift(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.1, 0.2, 0.3, 1);
    HdMaterialNetwork2 network = chainOf("ND_add_vector3", { { "in1", VtValue(GfVec3f(1.f, 2.f, 3.f)) }, { "in2", VtValue(GfVec3f(0.5f, 0.5f, 0.5f)) } }, "ND_transformmatrix_vector3M4", "in");
    network.nodes[SdfPath("/Mat/N")].parameters[TfToken("mat")] = VtValue(shift);
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    const MtlxTranslation translation = MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_GT(countNodes(translation, "cycles_vector_math"), 0);

    const MtlxTranslation folded = translate("ND_transformmatrix_vector3M4", { { "in", VtValue(GfVec3f(1.f, 2.f, 3.f)) }, { "mat", VtValue(shift) } });
    ASSERT_TRUE(folded.translated()) << describe(folded);
    EXPECT_EQ(0, countNodes(folded, "cycles_vector_math"));
}

TEST(MtlxCyclesMath, SpacesTransformThroughVectorTransform)
{
    const MtlxTranslation translation = translate("ND_transformpoint_vector3", { { "in", VtValue(GfVec3f(1.f, 2.f, 3.f)) }, { "fromspace", VtValue(std::string("model")) }, { "tospace", VtValue(std::string("world")) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countNodes(translation, "cycles_vector_transform"));
}

TEST(MtlxCyclesMath, UnknownSpaceIsUntranslatable)
{
    const MtlxTranslation translation = translate("ND_transformvector_vector3", { { "in", VtValue(GfVec3f(1.f, 2.f, 3.f)) }, { "fromspace", VtValue(std::string("tangent")) }, { "tospace", VtValue(std::string("world")) } });
    EXPECT_FALSE(translation.translated());
}

TEST(MtlxCyclesColour, EveryColourNodeDefIsMappedOrListedUnsupported)
{
    std::set<std::string> unsupported;
    for (const MtlxCyclesColourUnsupported& entry : mtlxCyclesColourUnsupported()) {
        EXPECT_FALSE(entry.reason.empty()) << entry.nodeDef;
        unsupported.insert(entry.nodeDef);
    }
    const std::set<std::string> categories = { "extract", "combine2", "combine3", "combine4", "dot", "mix", "remap", "luminance", "rgbtohsv", "hsvtorgb", "premult", "unpremult",
                                               "burn", "dodge", "screen", "difference", "plus", "minus", "disjointover", "over", "in", "out", "mask", "matte", "inside", "outside" };
    const std::shared_ptr<const MtlxBackend> backend = mtlxCyclesBackend();
    int mapped = 0;
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string type = nodeDef->getType();
        if (!categories.count(nodeDef->getNodeString()) || !nodeDef->getNamespace().empty() || MtlxLibrary::graphImplementation(nodeDef)
            || (type.size() >= 6 && type.compare(type.size() - 6, 6, "shader") == 0)) {
            continue;
        }
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        const bool isMapped = backend->mapping(name) != nullptr;
        EXPECT_NE(isMapped, unsupported.count(name) != 0) << name << (isMapped ? " is mapped and listed unsupported" : " is neither mapped nor listed unsupported");
        mapped += isMapped ? 1 : 0;
    }
    EXPECT_GT(mapped, 60);
}

TEST(MtlxCyclesColour, OnlyNonNumericAndMatrixNodesAreUnsupported)
{
    for (const MtlxCyclesColourUnsupported& entry : mtlxCyclesColourUnsupported()) {
        const bool expected = entry.nodeDef.find("matrix") != std::string::npos || entry.nodeDef.find("string") != std::string::npos || entry.nodeDef.find("filename") != std::string::npos;
        EXPECT_TRUE(expected) << entry.nodeDef << ": " << entry.reason;
    }
}

TEST(MtlxCyclesColour, NodeGraphDefinitionsInlineToMappedNodes)
{
    for (const char* name : { "ND_contrast_color3", "ND_contrast_color4", "ND_range_color3", "ND_hsvadjust_color3", "ND_saturate_color3", "ND_saturate_color4", "ND_colorcorrect_color3",
                              "ND_overlay_color3", "ND_smoothstep_color3", "ND_separate3_color3", "ND_separate4_color4", "ND_convert_color3_vector3", "ND_convert_float_color3",
                              "ND_srgb_texture_to_lin_rec709_color3", "ND_srgb_texture_to_lin_rec709_color4", "ND_acescg_to_lin_rec709_color3", "ND_acescg_to_lin_rec709_color4" }) {
        const MtlxTranslation translation = translate(name, {});
        EXPECT_TRUE(translation.translated()) << name << "\n"
                                              << describe(translation);
    }
}

TEST(MtlxCyclesColour, ChannelNodesWireIntoSeparateAndCombineNodes)
{
    const std::map<std::string, VtValue> colour = { { "in1", VtValue(GfVec3f(0.1f, 0.2f, 0.3f)) }, { "in2", VtValue(GfVec3f(0.2f, 0.2f, 0.2f)) } };
    const MtlxTranslation extract = translateChain("ND_add_color3", colour, "ND_extract_color3", "in");
    ASSERT_TRUE(extract.translated()) << describe(extract);
    EXPECT_EQ(1, countNodes(extract, "cycles_separate_color"));
    const MtlxTranslation hsv = translateChain("ND_add_color3", colour, "ND_rgbtohsv_color3", "in");
    ASSERT_TRUE(hsv.translated()) << describe(hsv);
    EXPECT_EQ(1, countNodes(hsv, "cycles_separate_color"));
    EXPECT_EQ(1, countNodes(hsv, "cycles_combine_color"));
}

TEST(MtlxCyclesColour, CompositingNodesUseMathAndVectorMath)
{
    const MtlxTranslation mask = translateChain("ND_add_float", { { "in1", VtValue(0.25f) }, { "in2", VtValue(0.5f) } }, "ND_inside_float", "in");
    ASSERT_TRUE(mask.translated()) << describe(mask);
    EXPECT_EQ(2, countNodes(mask, "cycles_math"));
    const MtlxTranslation blend = translate("ND_plus_color3", { { "fg", VtValue(GfVec3f(0.1f, 0.2f, 0.3f)) }, { "bg", VtValue(GfVec3f(0.4f, 0.4f, 0.4f)) }, { "mix", VtValue(0.5f) } });
    ASSERT_TRUE(blend.translated()) << describe(blend);
    EXPECT_GT(countNodes(blend, "cycles_vector_math"), 0);
}

TEST(MtlxCyclesColour, AdjustmentNodesUseDotProductAndHsvNodes)
{
    const std::map<std::string, VtValue> colour = { { "in1", VtValue(GfVec3f(0.1f, 0.2f, 0.3f)) }, { "in2", VtValue(GfVec3f(0.2f, 0.2f, 0.2f)) } };
    const MtlxTranslation luminance = translateChain("ND_add_color3", colour, "ND_luminance_color3", "in");
    ASSERT_TRUE(luminance.translated()) << describe(luminance);
    EXPECT_EQ(2, countNodes(luminance, "cycles_vector_math"));
    const MtlxTranslation hsv = translateChain("ND_add_color3", colour, "ND_hsvtorgb_color3", "in");
    ASSERT_TRUE(hsv.translated()) << describe(hsv);
    EXPECT_EQ(1, countNodes(hsv, "cycles_combine_color"));
}

namespace {
// The node under test as the material's surface terminal.
MtlxTranslation
translateSurface(const std::string& nodeDef,
                 const std::map<std::string, VtValue>& values)
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken(nodeDef);
    for (const auto& value : values) {
        node.parameters[TfToken(value.first)] = value.second;
    }
    network.nodes[SdfPath("/Mat/N")] = node;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/N"), TfToken("out") };
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);

    return MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
}

// A node of any output width, read back through a node of its own type that takes it whole or, for
// a 4-wide result, through an extract that reads both native connections.
MtlxTranslation
translateReadBack(const std::string& nodeDef,
                  const std::string& type,
                  const std::map<std::string, VtValue>& values)
{
    if (type == "color4" || type == "vector4") {
        return translateChain(nodeDef, values, "ND_extract_" + type, "in");
    }

    return translate(nodeDef, values);
}
} // anon namespace

TEST(MtlxCyclesCoverage, UnlitSurfaceIsAnEmissionClosure)
{
    const MtlxTranslation plain = translateSurface("ND_surface_unlit", { { "emission_color", VtValue(GfVec3f(0.2f, 0.4f, 0.6f)) } });
    ASSERT_TRUE(plain.translated()) << describe(plain);
    EXPECT_EQ(1, countNodes(plain, "cycles_emission"));
    EXPECT_EQ(0, countNodes(plain, "cycles_mix_closure"));
    EXPECT_EQ(0, countNodes(plain, "cycles_principled_bsdf"));

    const MtlxTranslation faded = translateSurface("ND_surface_unlit", { { "opacity", VtValue(0.5f) }, { "transmission", VtValue(0.25f) } });
    ASSERT_TRUE(faded.translated()) << describe(faded);
    EXPECT_EQ(1, countNodes(faded, "cycles_emission"));
    EXPECT_EQ(2, countNodes(faded, "cycles_transparent_bsdf"));
    EXPECT_EQ(2, countNodes(faded, "cycles_mix_closure"));
}

TEST(MtlxCyclesCoverage, ShaderMixesAndPassThroughsTranslate)
{
    for (const char* name : { "ND_mix_surfaceshader", "ND_mix_volumeshader", "ND_dot_surfaceshader", "ND_dot_volumeshader" }) {
        const MtlxTranslation translation = translateSurface(name, {});
        EXPECT_TRUE(translation.translated()) << name << "\n"
                                              << describe(translation);
    }
    HdMaterialNetwork2 network;
    HdMaterialNode2 first;
    first.nodeTypeId = TfToken("ND_surface_unlit");
    HdMaterialNode2 second;
    second.nodeTypeId = TfToken("ND_surface_unlit");
    second.parameters[TfToken("emission_color")] = VtValue(GfVec3f(1.f, 0.f, 0.f));
    HdMaterialNode2 mix;
    mix.nodeTypeId = TfToken("ND_mix_surfaceshader");
    mix.parameters[TfToken("mix")] = VtValue(0.5f);
    mix.inputConnections[TfToken("bg")] = { HdMaterialConnection2 { SdfPath("/Mat/A"), TfToken("out") } };
    mix.inputConnections[TfToken("fg")] = { HdMaterialConnection2 { SdfPath("/Mat/B"), TfToken("out") } };
    network.nodes[SdfPath("/Mat/A")] = first;
    network.nodes[SdfPath("/Mat/B")] = second;
    network.nodes[SdfPath("/Mat/N")] = mix;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/N"), TfToken("out") };
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    const MtlxTranslation mixed = MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
    ASSERT_TRUE(mixed.translated()) << describe(mixed);
    EXPECT_EQ(2, countNodes(mixed, "cycles_emission"));
    EXPECT_EQ(1, countNodes(mixed, "cycles_mix_closure"));
}

TEST(MtlxCyclesCoverage, BlurIsRejectedAndBlackbodyMapsToTheNativeNode)
{
    const MtlxTranslation blur = translate("ND_blur_float", { { "in", VtValue(0.5f) } });
    EXPECT_FALSE(blur.translated());

    const MtlxTranslation blackbody = translateChain("ND_blackbody", { { "temperature", VtValue(3000.f) } }, "ND_extract_color3", "in");
    ASSERT_TRUE(blackbody.translated()) << describe(blackbody);
    EXPECT_EQ(1, countNodes(blackbody, "cycles_blackbody"));
}

TEST(MtlxCyclesCoverage, ConstantsOfEveryTypeBecomeValueAndColourNodes)
{
    const MtlxTranslation integer = translate("ND_constant_integer", { { "value", VtValue(3) } });
    ASSERT_TRUE(integer.translated()) << describe(integer);
    EXPECT_GE(countNodes(integer, "cycles_value"), 1);
    const MtlxTranslation boolean = translate("ND_constant_boolean", { { "value", VtValue(true) } });
    ASSERT_TRUE(boolean.translated()) << describe(boolean);
    EXPECT_GE(countNodes(boolean, "cycles_value"), 1);
    const MtlxTranslation vector2 = translate("ND_constant_vector2", { { "value", VtValue(GfVec2f(0.25f, 0.5f)) } });
    ASSERT_TRUE(vector2.translated()) << describe(vector2);
    EXPECT_GE(countNodes(vector2, "cycles_color"), 1);
    for (const char* type : { "vector4", "color4" }) {
        const std::string name = std::string("ND_constant_") + type;
        const MtlxTranslation wide = translateReadBack(name, type, { { "value", VtValue(GfVec4f(0.1f, 0.2f, 0.3f, 0.4f)) } });
        ASSERT_TRUE(wide.translated()) << name << "\n"
                                       << describe(wide);
        EXPECT_GE(countNodes(wide, "cycles_color"), 1) << name;
    }
}

TEST(MtlxCyclesCoverage, RampsAndSplitsReadTheTextureCoordinate)
{
    for (const char* family : { "ramplr", "ramptb", "splitlr", "splittb" }) {
        for (const char* type : { "float", "color3", "color4", "vector2", "vector3", "vector4" }) {
            const std::string name = std::string("ND_") + family + "_" + type;
            const MtlxTranslation translation = translateReadBack(name, type, {});
            ASSERT_TRUE(translation.translated()) << name << "\n"
                                                  << describe(translation);
            EXPECT_GE(countNodes(translation, "cycles_uvmap"), 1) << name;
            EXPECT_GE(countNodes(translation, "cycles_separate_xyz"), 1) << name;
        }
    }
    const MtlxTranslation ramp = translate("ND_ramplr_color3", {});
    ASSERT_TRUE(ramp.translated()) << describe(ramp);
    EXPECT_GE(countNodes(ramp, "cycles_mix"), 1);
    const MtlxTranslation split = translate("ND_splitlr_float", {});
    ASSERT_TRUE(split.translated()) << describe(split);
}

TEST(MtlxCyclesCoverage, ViewDirectionIsTheNegatedIncomingVector)
{
    const MtlxTranslation world = translateChain("ND_viewdirection_vector3", {}, "ND_magnitude_vector3", "in");
    ASSERT_TRUE(world.translated()) << describe(world);
    // The surface at the end of the chain reads default geometry of its own, so the count is taken
    // against a chain that reads none.
    const MtlxTranslation baseline = translateChain("ND_constant_vector3", {}, "ND_magnitude_vector3", "in");
    ASSERT_TRUE(baseline.translated()) << describe(baseline);
    EXPECT_EQ(countNodes(baseline, "cycles_geometry") + 1, countNodes(world, "cycles_geometry"));
    EXPECT_EQ(0, countNodes(world, "cycles_vector_transform"));
    const MtlxTranslation object = translateChain("ND_viewdirection_vector3", { { "space", VtValue(std::string("object")) } }, "ND_magnitude_vector3", "in");
    ASSERT_TRUE(object.translated()) << describe(object);
    EXPECT_EQ(1, countNodes(object, "cycles_vector_transform"));
    const MtlxTranslation gooch = translateSurface("ND_gooch_shade", {});
    EXPECT_TRUE(gooch.translated()) << describe(gooch);
}

TEST(MtlxCyclesCoverage, ConstantMatrixNodesFeedTheColourTransformsAndLeaveNoNode)
{
    for (const char* name : { "ND_acescg_to_lin_rec709_color3", "ND_lin_displayp3_to_lin_rec709_color4", "ND_adobergb_to_lin_rec709_color3", "ND_g22_ap1_to_lin_rec709_color4" }) {
        const std::string type = std::string(name).back() == '4' ? "color4" : "color3";
        const MtlxTranslation translation = translateReadBack(name, type, {});
        ASSERT_TRUE(translation.translated()) << name << "\n"
                                              << describe(translation);
        EXPECT_EQ(0, countNodes(translation, "cycles_matrix_constant")) << name;
        for (const auto& node : translation.network.nodes) {
            EXPECT_FALSE(node.second.foldedOnly) << name;
        }
    }
    const std::shared_ptr<const MtlxBackend> backend = mtlxCyclesBackend();
    for (const char* name : { "ND_constant_matrix33", "ND_constant_matrix44" }) {
        EXPECT_TRUE(backend->mapping(name) != nullptr) << name;
    }
    EXPECT_TRUE(backend->mapping("ND_determinant_matrix33") == nullptr);
}

class USDRenderCyclesMtlxMathTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    static bool write(const QString& path,
                      const std::string& text)
    {
        std::ofstream out(path.toStdString().c_str());
        out << text;

        return bool(out);
    }

    bool renderMaterial(const std::string& document,
                        std::vector<float>* rgba,
                        NodePtr* render)
    {
        HydraRender::releaseAllCpuEngines();
        const QString dir = _dir.path();
        const QString stage = dir + QString::fromUtf8("/stage") + QString::number(_files) + QString::fromUtf8(".usda");
        // A path of its own per render: the layer registry hands back a layer still open under the same path with its old contents.
        const QString materialName = QString::fromUtf8("material") + QString::number(_files) + QString::fromUtf8(".mtlx");
        const QString mtlx = dir + QString::fromUtf8("/") + materialName;
        std::string stageText = kStage;
        for (std::size_t at = stageText.find("material.mtlx"); at != std::string::npos; at = stageText.find("material.mtlx", at)) {
            stageText.replace(at, 13, materialName.toStdString());
        }
        ++_files;
        if (!_dir.isValid() || !write(stage, stageText) || !write(mtlx, document)) {
            ADD_FAILURE() << "cannot write the stage under " << dir.toStdString();

            return false;
        }
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        *render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !*render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>((*render)->getKnobByName(kUSDRenderParamRenderer).get());
        if (!file || !renderer) {
            ADD_FAILURE() << "USDRead or USDRender lacks a knob";

            return false;
        }
        file->setValue(stage.toStdString());
        bool found = false;
        const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size() && !found; ++i) {
            if (entries[i].id == kRenderDelegateCyclesId) {
                renderer->setValue((int)i);
                found = true;
            }
        }
        if (!found) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

            return false;
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, *render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize)) {
            return false;
        }
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(*render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error)) {
            ADD_FAILURE() << error;

            return false;
        }
        if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)kSize * (std::size_t)kSize * 4) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        *rgba = planes[0].pixels;

        return true;
    }

    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(USDRenderCyclesMtlxMathTest, EveryFamilyRendersItsExpectedValueAtTheCentrePixel)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const std::size_t centre = ((std::size_t)(kSize / 2) * (std::size_t)kSize + (std::size_t)(kSize / 2)) * 4;
    std::vector<Family> all = families();
    for (const Family& family : colourFamilies()) {
        all.push_back(family);
    }
    for (const Family& family : all) {
        std::vector<float> pixels;
        NodePtr render;
        ASSERT_TRUE(renderMaterial(emissionDocument(family), &pixels, &render)) << family.name;
        EXPECT_FALSE(render->hasPersistentMessage()) << family.name;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(family.expected[c], pixels[centre + c], 1e-4f) << family.name << " channel " << c;
        }
    }
}

namespace {
std::vector<const MtlxNode*>
nodesOf(const MtlxTranslation& translation,
        const std::string& nodeDef)
{
    std::vector<const MtlxNode*> found;
    for (const auto& node : translation.network.nodes) {
        if (node.second.nodeDef == nodeDef) {
            found.push_back(&node.second);
        }
    }
    return found;
}

std::string
stringParameterOf(const MtlxNode& node,
                  const char* name)
{
    const auto it = node.parameters.find(name);
    return it != node.parameters.end() && it->second.value.IsHolding<std::string>() ? it->second.value.UncheckedGet<std::string>() : std::string();
}

int
countMath(const MtlxTranslation& translation,
          const std::string& mathType)
{
    int count = 0;
    for (const MtlxNode* node : nodesOf(translation, "cycles_math")) {
        count += stringParameterOf(*node, "math_type") == mathType ? 1 : 0;
    }
    return count;
}

bool
hasColour(const MtlxTranslation& translation,
          const std::string& nodeDef,
          const char* socket,
          const GfVec3f& expected)
{
    for (const MtlxNode* node : nodesOf(translation, nodeDef)) {
        const auto it = node->parameters.find(socket);
        if (it != node->parameters.end() && it->second.value.IsHolding<GfVec3f>()) {
            const GfVec3f& c = it->second.value.UncheckedGet<GfVec3f>();
            if (std::fabs(c[0] - expected[0]) < 1e-4f && std::fabs(c[1] - expected[1]) < 1e-4f && std::fabs(c[2] - expected[2]) < 1e-4f) {
                return true;
            }
        }
    }
    return false;
}

MtlxTranslation
translateDriven(const std::string& shader,
                const std::map<std::string, VtValue>& values,
                const std::string& input,
                const std::string& driver,
                const std::map<std::string, VtValue>& driverValues)
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 node;
    node.nodeTypeId = TfToken(shader);
    for (const auto& value : values) {
        node.parameters[TfToken(value.first)] = value.second;
    }
    HdMaterialNode2 source;
    source.nodeTypeId = TfToken(driver);
    for (const auto& value : driverValues) {
        source.parameters[TfToken(value.first)] = value.second;
    }
    std::string output = "out";
    const MaterialX::NodeDefPtr definition = MtlxLibrary::standard().document()->getNodeDef(driver);
    if (definition && !definition->getActiveOutputs().empty()) {
        output = definition->getActiveOutputs().front()->getName();
    }
    node.inputConnections[TfToken(input)] = { HdMaterialConnection2 { SdfPath("/Mat/A"), TfToken(output) } };
    network.nodes[SdfPath("/Mat/A")] = source;
    network.nodes[SdfPath("/Mat/N")] = node;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/N"), TfToken("out") };
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);

    return MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
}

const MtlxNode*
principledOf(const MtlxTranslation& translation)
{
    const std::vector<const MtlxNode*> nodes = nodesOf(translation, "cycles_principled_bsdf");
    return nodes.size() == 1 ? nodes.front() : nullptr;
}

const std::map<std::string, VtValue> kNoValues;
const char* const kTexture = "natron://test";
} // anon namespace

TEST(MtlxCyclesFidelity, IfEqualIsBuiltFromStrictComparisonsAndAnOrderedGuard)
{
    const MtlxTranslation translation = translateChain("ND_add_float", { { "in1", VtValue(1.f) }, { "in2", VtValue(0.f) } }, "ND_ifequal_float", "value1");
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(1, countMath(translation, "compare"));
    EXPECT_GE(countMath(translation, "less_than"), 1);
    EXPECT_GE(countMath(translation, "greater_than"), 1);
    for (const MtlxNode* node : nodesOf(translation, "cycles_math")) {
        if (stringParameterOf(*node, "math_type") == "compare") {
            const auto epsilon = node->parameters.find("value3");
            ASSERT_TRUE(epsilon != node->parameters.end());
            ASSERT_TRUE(epsilon->second.value.IsHolding<float>());
            EXPECT_EQ(0.f, epsilon->second.value.UncheckedGet<float>());
        }
    }
}

TEST(MtlxCyclesFidelity, ColouredOpacityIsItsLuminanceWhetherLiteralOrConnected)
{
    const float luminance = 0.2126f * 0.2f + 0.7152f * 0.4f + 0.0722f * 0.6f;
    const MtlxTranslation literal = translateSurface("ND_standard_surface_surfaceshader", { { "opacity", VtValue(GfVec3f(0.2f, 0.4f, 0.6f)) } });
    ASSERT_TRUE(literal.translated()) << describe(literal);
    const MtlxNode* principled = principledOf(literal);
    ASSERT_TRUE(principled != nullptr);
    const auto alpha = principled->parameters.find("alpha");
    ASSERT_TRUE(alpha != principled->parameters.end());
    ASSERT_TRUE(alpha->second.value.IsHolding<float>());
    EXPECT_NEAR(luminance, alpha->second.value.UncheckedGet<float>(), 1e-5f);

    const MtlxTranslation connected = translateDriven("ND_standard_surface_surfaceshader", kNoValues, "opacity", "ND_add_color3", { { "in1", VtValue(GfVec3f(0.1f, 0.2f, 0.3f)) }, { "in2", VtValue(GfVec3f(0.1f, 0.2f, 0.3f)) } });
    ASSERT_TRUE(connected.translated()) << describe(connected);
    EXPECT_EQ(1, countNodes(connected, "cycles_rgb_to_bw"));
}

TEST(MtlxCyclesFidelity, ThinWalledThroughAConstantNodeIsHonouredAndPerPixelIsApproximated)
{
    const MtlxTranslation folded = translateDriven("ND_standard_surface_surfaceshader", kNoValues, "thin_walled", "ND_constant_boolean", { { "value", VtValue(true) } });
    ASSERT_TRUE(folded.translated()) << describe(folded);
    for (const MtlxApproximation& approximation : folded.approximations) {
        EXPECT_NE("thin_walled", approximation.input);
    }
    const MtlxNode* principled = principledOf(folded);
    ASSERT_TRUE(principled != nullptr);
    const auto thin = principled->parameters.find("thin_wall");
    ASSERT_TRUE(thin != principled->parameters.end());
    ASSERT_TRUE(thin->second.value.IsHolding<int>());
    EXPECT_EQ(1, thin->second.value.UncheckedGet<int>());

    const MtlxTranslation dynamic = translateDriven("ND_standard_surface_surfaceshader", kNoValues, "thin_walled", "ND_geompropvalue_boolean", { { "geomprop", VtValue(std::string("flag")) } });
    ASSERT_TRUE(dynamic.translated()) << describe(dynamic);
    const MtlxNode* kept = principledOf(dynamic);
    ASSERT_TRUE(kept != nullptr);
    EXPECT_EQ(0u, kept->parameters.count("thin_wall"));
    bool flagged = false;
    for (const MtlxApproximation& approximation : dynamic.approximations) {
        flagged = flagged || approximation.input == "thin_walled";
    }
    EXPECT_TRUE(flagged);
}

TEST(MtlxCyclesFidelity, ConnectedSpecularWorkflowAndOpacityThresholdAreWiredNotDropped)
{
    const MtlxTranslation workflow = translateDriven("ND_UsdPreviewSurface_surfaceshader", kNoValues, "useSpecularWorkflow", "ND_geompropvalue_integer", { { "geomprop", VtValue(std::string("flag")) } });
    ASSERT_TRUE(workflow.translated()) << describe(workflow);
    const MtlxNode* principled = principledOf(workflow);
    ASSERT_TRUE(principled != nullptr);
    EXPECT_EQ(1u, principled->connections.count("metallic"));
    EXPECT_EQ(1u, principled->connections.count("specular_tint"));

    const MtlxTranslation threshold = translateDriven("ND_UsdPreviewSurface_surfaceshader", kNoValues, "opacityThreshold", "ND_add_float", { { "in1", VtValue(0.25f) }, { "in2", VtValue(0.25f) } });
    ASSERT_TRUE(threshold.translated()) << describe(threshold);
    EXPECT_GE(countMath(threshold, "less_than"), 1);
    EXPECT_GE(countMath(threshold, "greater_than"), 1);
    ASSERT_TRUE(principledOf(threshold) != nullptr);
    EXPECT_EQ(1u, principledOf(threshold)->connections.count("alpha"));
}

TEST(MtlxCyclesFidelity, ConnectedGltfAlphaModeSelectsByComparison)
{
    const MtlxTranslation translation = translateDriven("ND_gltf_pbr_surfaceshader", kNoValues, "alpha_mode", "ND_geompropvalue_integer", { { "geomprop", VtValue(std::string("flag")) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(3, countMath(translation, "compare"));
    ASSERT_TRUE(principledOf(translation) != nullptr);
    EXPECT_EQ(1u, principledOf(translation)->connections.count("alpha"));
}

TEST(MtlxCyclesFidelity, ConstantAddressModeReturnsTheDefaultOutsideTheImage)
{
    const std::map<std::string, VtValue> image = { { "file", VtValue(SdfAssetPath(kTexture)) }, { "default", VtValue(GfVec3f(0.25f, 0.5f, 0.75f)) }, { "uaddressmode", VtValue(std::string("constant")) }, { "vaddressmode", VtValue(std::string("constant")) } };
    const MtlxTranslation constant = translate("ND_image_color3", image);
    ASSERT_TRUE(constant.translated()) << describe(constant);
    const std::vector<const MtlxNode*> textures = nodesOf(constant, "cycles_image_texture");
    ASSERT_EQ(1u, textures.size());
    EXPECT_EQ("black", stringParameterOf(*textures.front(), "extension"));
    EXPECT_GE(countMath(constant, "less_than"), 2);
    EXPECT_GE(countMath(constant, "greater_than"), 2);
    EXPECT_GE(countNodes(constant, "cycles_mix"), 1);
    EXPECT_TRUE(hasColour(constant, "cycles_mix", "color2", GfVec3f(0.25f, 0.5f, 0.75f)));

    std::map<std::string, VtValue> periodic = image;
    periodic["uaddressmode"] = VtValue(std::string("periodic"));
    periodic["vaddressmode"] = VtValue(std::string("periodic"));
    const MtlxTranslation plain = translate("ND_image_color3", periodic);
    ASSERT_TRUE(plain.translated()) << describe(plain);
    EXPECT_EQ(0, countNodes(plain, "cycles_mix"));
}

TEST(MtlxCyclesFidelity, ImageLayerAndFrameControlsAreReportedAsApproximations)
{
    std::map<std::string, VtValue> image = { { "file", VtValue(SdfAssetPath(kTexture)) } };
    const MtlxTranslation untouched = translate("ND_image_color3", image);
    ASSERT_TRUE(untouched.translated()) << describe(untouched);
    EXPECT_TRUE(untouched.approximations.empty());

    image["layer"] = VtValue(std::string("diffuse"));
    image["frameoffset"] = VtValue(3);
    const MtlxTranslation authored = translate("ND_image_color3", image);
    ASSERT_TRUE(authored.translated()) << describe(authored);
    std::set<std::string> inputs;
    for (const MtlxApproximation& approximation : authored.approximations) {
        inputs.insert(approximation.input);
    }
    EXPECT_EQ(1u, inputs.count("layer"));
    EXPECT_EQ(1u, inputs.count("frameoffset"));
}

TEST(MtlxCyclesFidelity, BurleyRoughnessIsReportedAsAnApproximation)
{
    const MtlxTranslation translation = translateSurface("ND_burley_diffuse_bsdf", { { "roughness", VtValue(0.5f) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    bool flagged = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        flagged = flagged || approximation.input == "roughness";
    }
    EXPECT_TRUE(flagged);
}

TEST(MtlxCyclesFidelity, NormalMapKeepsBothScalesAndTheAuthoredBasis)
{
    const MtlxTranslation uniform = translate("ND_normalmap_float", { { "in", VtValue(GfVec3f(0.5f, 0.5f, 1.f)) }, { "scale", VtValue(2.f) } }, "normal");
    ASSERT_TRUE(uniform.translated()) << describe(uniform);
    EXPECT_EQ(0, countNodes(uniform, "cycles_normal_map"));
    EXPECT_GE(countNodes(uniform, "cycles_geometry"), 1);

    const MtlxTranslation fractional = translate("ND_normalmap_float", { { "in", VtValue(GfVec3f(0.75f, 0.5f, 0.6f)) }, { "scale", VtValue(0.5f) } }, "normal");
    ASSERT_TRUE(fractional.translated()) << describe(fractional);
    EXPECT_EQ(0, countNodes(fractional, "cycles_normal_map"));

    const MtlxTranslation unit = translate("ND_normalmap_float", { { "in", VtValue(GfVec3f(0.5f, 0.5f, 1.f)) }, { "scale", VtValue(1.f) } }, "normal");
    ASSERT_TRUE(unit.translated()) << describe(unit);
    EXPECT_EQ(1, countNodes(unit, "cycles_normal_map"));

    const MtlxTranslation unequal = translate("ND_normalmap_vector2", { { "in", VtValue(GfVec3f(0.5f, 0.5f, 1.f)) }, { "scale", VtValue(GfVec2f(1.f, 2.f)) } }, "normal");
    ASSERT_TRUE(unequal.translated()) << describe(unequal);
    EXPECT_EQ(0, countNodes(unequal, "cycles_normal_map"));
    EXPECT_GE(countNodes(unequal, "cycles_geometry"), 1);

    const MtlxTranslation equalPair = translate("ND_normalmap_vector2", { { "in", VtValue(GfVec3f(0.5f, 0.5f, 1.f)) }, { "scale", VtValue(GfVec2f(2.f, 2.f)) } }, "normal");
    ASSERT_TRUE(equalPair.translated()) << describe(equalPair);
    EXPECT_EQ(0, countNodes(equalPair, "cycles_normal_map"));

    const MtlxTranslation unitPair = translate("ND_normalmap_vector2", { { "in", VtValue(GfVec3f(0.5f, 0.5f, 1.f)) }, { "scale", VtValue(GfVec2f(1.f, 1.f)) } }, "normal");
    ASSERT_TRUE(unitPair.translated()) << describe(unitPair);
    EXPECT_EQ(1, countNodes(unitPair, "cycles_normal_map"));

    HdMaterialNetwork2 driven = networkOf("ND_normalmap_float", { { "in", VtValue(GfVec3f(0.5f, 0.5f, 1.f)) } }, "normal");
    HdMaterialNode2 tangent;
    tangent.nodeTypeId = TfToken("ND_tangent_vector3");
    driven.nodes[SdfPath("/Mat/A")] = tangent;
    driven.nodes[SdfPath("/Mat/N")].inputConnections[TfToken("tangent")] = { HdMaterialConnection2 { SdfPath("/Mat/A"), TfToken("out") } };
    HdMaterialNetwork2Interface drivenInterface(SdfPath("/Mat"), &driven);
    const MtlxTranslation basis = MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&drivenInterface);
    ASSERT_TRUE(basis.translated()) << describe(basis);
    EXPECT_EQ(0, countNodes(basis, "cycles_normal_map"));
    EXPECT_GE(countNodes(basis, "cycles_geometry"), 1);
}

TEST(MtlxCyclesFidelity, NormalMapOfAnAllZeroInputIsTheBaseNormal)
{
    const MtlxTranslation black = translate("ND_normalmap_vector2", { { "in", VtValue(GfVec3f(0.f, 0.f, 0.f)) }, { "scale", VtValue(GfVec2f(1.f, 2.f)) } }, "normal");
    ASSERT_TRUE(black.translated()) << describe(black);
    EXPECT_EQ(0, countNodes(black, "cycles_normal_map"));
    EXPECT_GE(countNodes(black, "cycles_geometry"), 1);
    // The nodedef's default bitangent (Bworld) is a cross product and a normalize that the early exit leaves unused.
    for (const MtlxNode* node : nodesOf(black, "cycles_vector_math")) {
        const std::string type = stringParameterOf(*node, "math_type");
        EXPECT_TRUE(type == "cross_product" || type == "normalize") << type;
    }

    for (const char* nodeDef : { "ND_normalmap_float", "ND_normalmap_vector2" }) {
        HdMaterialNetwork2 driven = networkOf(nodeDef, kNoValues, "normal");
        HdMaterialNode2 source;
        source.nodeTypeId = TfToken("ND_geompropvalue_vector3");
        source.parameters[TfToken("geomprop")] = VtValue(std::string("flag"));
        driven.nodes[SdfPath("/Mat/C")] = source;
        driven.nodes[SdfPath("/Mat/N")].inputConnections[TfToken("in")] = { HdMaterialConnection2 { SdfPath("/Mat/C"), TfToken("out") } };
        HdMaterialNetwork2Interface drivenInterface(SdfPath("/Mat"), &driven);
        const MtlxTranslation connected = MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&drivenInterface);
        ASSERT_TRUE(connected.translated()) << describe(connected);
        bool measured = false;
        for (const MtlxNode* node : nodesOf(connected, "cycles_vector_math")) {
            measured = measured || stringParameterOf(*node, "math_type") == "length";
        }
        EXPECT_TRUE(measured);
        EXPECT_GE(countMath(connected, "greater_than"), 1);
        EXPECT_GE(countNodes(connected, "cycles_mix"), 1);
    }
}

namespace {
HdMaterialConnection2
wire(const char* node)
{
    return HdMaterialConnection2 { SdfPath(std::string("/Mat/") + node), TfToken("out") };
}

// The pattern Blender's MaterialX export writes for a bump: an image's height through
// heighttonormal (/Mat/Height) into a normalmap per surface input, each named after its input.
HdMaterialNetwork2
heightNetwork(const std::vector<std::string>& surfaceInputs,
              const std::map<std::string, VtValue>& heightValues = { { "scale", VtValue(0.01f) } },
              bool imageHeight = true)
{
    HdMaterialNetwork2 network;
    if (imageHeight) {
        HdMaterialNode2 image;
        image.nodeTypeId = TfToken("ND_image_float");
        image.parameters[TfToken("file")] = VtValue(SdfAssetPath(kTexture));
        network.nodes[SdfPath("/Mat/Image")] = image;
    }
    HdMaterialNode2 height;
    height.nodeTypeId = TfToken("ND_heighttonormal_vector3");
    for (const auto& value : heightValues) {
        height.parameters[TfToken(value.first)] = value.second;
    }
    if (imageHeight) {
        height.inputConnections[TfToken("in")] = { wire("Image") };
    }
    network.nodes[SdfPath("/Mat/Height")] = height;
    HdMaterialNode2 surface;
    surface.nodeTypeId = TfToken("ND_standard_surface_surfaceshader");
    for (const std::string& input : surfaceInputs) {
        HdMaterialNode2 map;
        map.nodeTypeId = TfToken("ND_normalmap_float");
        map.inputConnections[TfToken("in")] = { wire("Height") };
        network.nodes[SdfPath("/Mat/Map_" + input)] = map;
        surface.inputConnections[TfToken(input)] = { HdMaterialConnection2 { SdfPath("/Mat/Map_" + input), TfToken("out") } };
    }
    network.nodes[SdfPath("/Mat/Surface")] = surface;
    network.terminals[TfToken("surface")] = wire("Surface");
    return network;
}

MtlxTranslation
translateNetwork(HdMaterialNetwork2& network)
{
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    return MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
}

float
floatParameterOf(const MtlxNode& node,
                 const char* name,
                 float fallback)
{
    const auto it = node.parameters.find(name);
    return it != node.parameters.end() && it->second.value.IsHolding<float>() ? it->second.value.UncheckedGet<float>() : fallback;
}

// The Bump nodes that bend the surface, as against the UV-unit probes, whose distance is a constant 1.
std::vector<const MtlxNode*>
mainBumpsOf(const MtlxTranslation& translation)
{
    std::vector<const MtlxNode*> found;
    for (const MtlxNode* node : nodesOf(translation, "cycles_bump")) {
        if (node->connections.count("distance")) {
            found.push_back(node);
        }
    }
    return found;
}

int
probeBumpsOf(const MtlxTranslation& translation)
{
    int count = 0;
    for (const MtlxNode* node : nodesOf(translation, "cycles_bump")) {
        count += !node->connections.count("distance") && floatParameterOf(*node, "distance", 0.f) == 1.f && node->connections.count("height") ? 1 : 0;
    }
    return count;
}

const MtlxNode*
sourceOf(const MtlxTranslation& translation,
         const MtlxNode& node,
         const char* input)
{
    const auto connection = node.connections.find(input);
    if (connection == node.connections.end()) {
        return nullptr;
    }
    const auto found = translation.network.nodes.find(connection->second.node);
    return found == translation.network.nodes.end() ? nullptr : &found->second;
}
} // anon namespace

TEST(MtlxCyclesFidelity, HeightToNormalIntoANormalMapIsOneBumpScaledByTheMeasuredUvUnit)
{
    HdMaterialNetwork2 network = heightNetwork({ "normal" });
    const MtlxTranslation translation = translateNetwork(network);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "cycles_normal_map"));
    EXPECT_EQ(0, countNodes(translation, "cycles_natron_height_to_normal"));
    EXPECT_EQ(3, countNodes(translation, "cycles_bump"));
    EXPECT_EQ(2, probeBumpsOf(translation));
    EXPECT_EQ(1, countMath(translation, "inversesqrt"));

    const std::vector<const MtlxNode*> bumps = mainBumpsOf(translation);
    ASSERT_EQ(1u, bumps.size());
    const MtlxNode& bump = *bumps.front();
    EXPECT_EQ(1.f, floatParameterOf(bump, "strength", 0.f));
    const MtlxNode* height = sourceOf(translation, bump, "height");
    ASSERT_TRUE(height != nullptr);
    EXPECT_EQ("cycles_separate_xyz", height->nodeDef);
    const MtlxNode* texture = sourceOf(translation, *height, "vector");
    ASSERT_TRUE(texture != nullptr);
    EXPECT_EQ("cycles_image_texture", texture->nodeDef);
    const MtlxNode* distance = sourceOf(translation, bump, "distance");
    ASSERT_TRUE(distance != nullptr);
    EXPECT_EQ("cycles_math", distance->nodeDef);
    EXPECT_EQ("multiply", stringParameterOf(*distance, "math_type"));
    // scale 0.01, normalmap scale 1, over MaterialX's factor of 16, times the measured UV unit.
    EXPECT_NEAR(6.25e-4f, floatParameterOf(*distance, "value1", 0.f), 1e-9f);
    const MtlxNode* unit = sourceOf(translation, *distance, "value2");
    ASSERT_TRUE(unit != nullptr);
    EXPECT_EQ("multiply_add", stringParameterOf(*unit, "math_type"));

    const MtlxNode* principled = principledOf(translation);
    ASSERT_TRUE(principled != nullptr);
    EXPECT_EQ(&bump, sourceOf(translation, *principled, "normal"));

    bool noted = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        noted = noted || (approximation.nodeDef == "ND_normalmap_float" && approximation.input == "in");
    }
    EXPECT_TRUE(noted);
}

TEST(MtlxCyclesFidelity, HeightToNormalOnANormalMapsBasisInputIsRefused)
{
    HdMaterialNetwork2 network = heightNetwork({ "normal" });
    network.nodes[SdfPath("/Mat/Map_normal")].inputConnections[TfToken("tangent")] = { wire("Height") };
    const MtlxTranslation translation = translateNetwork(network);
    EXPECT_FALSE(translation.translated());
    bool reported = false;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        reported = reported || (u.nodeDef == "ND_heighttonormal_vector3" && u.detail.find("normalmap") != std::string::npos);
    }
    EXPECT_TRUE(reported) << describe(translation);
}

TEST(MtlxCyclesFidelity, NegativeHeightToNormalScaleBendsTheOtherWay)
{
    HdMaterialNetwork2 network = heightNetwork({ "normal" }, { { "scale", VtValue(-0.02f) } });
    const MtlxTranslation translation = translateNetwork(network);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    const std::vector<const MtlxNode*> bumps = mainBumpsOf(translation);
    ASSERT_EQ(1u, bumps.size());
    const MtlxNode* distance = sourceOf(translation, *bumps.front(), "distance");
    ASSERT_TRUE(distance != nullptr);
    EXPECT_NEAR(-1.25e-3f, floatParameterOf(*distance, "value1", 0.f), 1e-9f);
}

TEST(MtlxCyclesFidelity, EachNormalMapReadingOneHeightToNormalGetsItsOwnBumpAndSharesTheProbe)
{
    HdMaterialNetwork2 network = heightNetwork({ "normal", "coat_normal" });
    const MtlxTranslation translation = translateNetwork(network);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "cycles_normal_map"));
    EXPECT_EQ(2u, mainBumpsOf(translation).size());
    EXPECT_EQ(2, probeBumpsOf(translation));
    EXPECT_EQ(1, countMath(translation, "inversesqrt"));
    const MtlxNode* principled = principledOf(translation);
    ASSERT_TRUE(principled != nullptr);
    const MtlxNode* base = sourceOf(translation, *principled, "normal");
    const MtlxNode* coat = sourceOf(translation, *principled, "coat_normal");
    ASSERT_TRUE(base != nullptr && coat != nullptr);
    EXPECT_EQ("cycles_bump", base->nodeDef);
    EXPECT_EQ("cycles_bump", coat->nodeDef);
    EXPECT_NE(base, coat);
}

namespace {
// An image height through an ND_bump into the surface's normal input, besides any heighttonormal
// pairing heightNetwork() adds for the inputs named.
HdMaterialNetwork2
bumpNetwork(float scale,
            const std::vector<std::string>& pairedInputs = {})
{
    HdMaterialNetwork2 network = heightNetwork(pairedInputs);
    HdMaterialNode2 bump;
    bump.nodeTypeId = TfToken("ND_bump_vector3");
    bump.parameters[TfToken("scale")] = VtValue(scale);
    bump.inputConnections[TfToken("height")] = { wire("Image") };
    network.nodes[SdfPath("/Mat/Bump")] = bump;
    network.nodes[SdfPath("/Mat/Surface")].inputConnections[TfToken("normal")] = { wire("Bump") };
    return network;
}
} // anon namespace

TEST(MtlxCyclesFidelity, BumpIsScaledByTheMeasuredUvUnitLikeMaterialX)
{
    HdMaterialNetwork2 network = bumpNetwork(0.01f);
    const MtlxTranslation translation = translateNetwork(network);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(3, countNodes(translation, "cycles_bump"));
    EXPECT_EQ(2, probeBumpsOf(translation));
    const std::vector<const MtlxNode*> bumps = mainBumpsOf(translation);
    ASSERT_EQ(1u, bumps.size());
    EXPECT_EQ(1.f, floatParameterOf(*bumps.front(), "strength", 0.f));
    const MtlxNode* distance = sourceOf(translation, *bumps.front(), "distance");
    ASSERT_TRUE(distance != nullptr);
    EXPECT_EQ("multiply", stringParameterOf(*distance, "math_type"));
    EXPECT_NEAR(6.25e-4f, floatParameterOf(*distance, "value1", 0.f), 1e-9f);
    const MtlxNode* unit = sourceOf(translation, *distance, "value2");
    ASSERT_TRUE(unit != nullptr);
    EXPECT_EQ("multiply_add", stringParameterOf(*unit, "math_type"));

    bool noted = false;
    for (const MtlxApproximation& approximation : translation.approximations) {
        noted = noted || (approximation.nodeDef == "ND_bump_vector3" && approximation.input == "height");
    }
    EXPECT_TRUE(noted);
}

TEST(MtlxCyclesFidelity, BumpSharesTheUvUnitProbeWithAHeightToNormalPairing)
{
    HdMaterialNetwork2 network = bumpNetwork(0.01f, { "coat_normal" });
    const MtlxTranslation translation = translateNetwork(network);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(2u, mainBumpsOf(translation).size());
    EXPECT_EQ(2, probeBumpsOf(translation));
    EXPECT_EQ(1, countMath(translation, "inversesqrt"));
}

TEST(MtlxCyclesFidelity, HeightToNormalReadByAnythingButANormalMapIsUntranslatable)
{
    HdMaterialNetwork2 network = heightNetwork({});
    HdMaterialNode2 mix;
    mix.nodeTypeId = TfToken("ND_mix_vector3");
    mix.parameters[TfToken("bg")] = VtValue(GfVec3f(0.f, 0.f, 1.f));
    mix.parameters[TfToken("mix")] = VtValue(0.5f);
    mix.inputConnections[TfToken("fg")] = { wire("Height") };
    network.nodes[SdfPath("/Mat/Mix")] = mix;
    network.nodes[SdfPath("/Mat/Surface")].inputConnections[TfToken("normal")] = { wire("Mix") };
    const MtlxTranslation translation = translateNetwork(network);
    ASSERT_FALSE(translation.translated());
    bool reported = false;
    for (const MtlxUntranslatable& u : translation.untranslatable) {
        reported = reported || (u.nodeDef == "ND_heighttonormal_vector3" && u.detail.find("normalmap") != std::string::npos);
    }
    EXPECT_TRUE(reported) << describe(translation);
}

TEST(MtlxCyclesFidelity, ConstantHeightToNormalLeavesTheSurfaceNormal)
{
    struct Case {
        const char* name;
        std::map<std::string, VtValue> height;
        bool image;
        float mapScale;
        bool constantNode;
    };
    const std::vector<Case> cases = {
        { "unconnected height", { { "in", VtValue(0.5f) }, { "scale", VtValue(0.01f) } }, false, 1.f, false },
        { "height from a constant node", { { "scale", VtValue(0.01f) } }, false, 1.f, true },
        { "heighttonormal scale 0", { { "scale", VtValue(0.f) } }, true, 1.f, false },
        { "normalmap scale 0", { { "scale", VtValue(0.01f) } }, true, 0.f, false },
    };
    for (const Case& c : cases) {
        HdMaterialNetwork2 network = heightNetwork({ "normal" }, c.height, c.image);
        if (c.constantNode) {
            HdMaterialNode2 value;
            value.nodeTypeId = TfToken("ND_constant_float");
            value.parameters[TfToken("value")] = VtValue(0.25f);
            network.nodes[SdfPath("/Mat/Value")] = value;
            network.nodes[SdfPath("/Mat/Height")].inputConnections[TfToken("in")] = { wire("Value") };
        }
        network.nodes[SdfPath("/Mat/Map_normal")].parameters[TfToken("scale")] = VtValue(c.mapScale);
        const MtlxTranslation translation = translateNetwork(network);
        ASSERT_TRUE(translation.translated()) << c.name << "\n"
                                              << describe(translation);
        EXPECT_EQ(0, countNodes(translation, "cycles_bump")) << c.name;
        EXPECT_EQ(0, countNodes(translation, "cycles_normal_map")) << c.name;
        const MtlxNode* principled = principledOf(translation);
        ASSERT_TRUE(principled != nullptr) << c.name;
        const MtlxNode* normal = sourceOf(translation, *principled, "normal");
        ASSERT_TRUE(normal != nullptr) << c.name;
        EXPECT_EQ("cycles_geometry", normal->nodeDef) << c.name;
    }
}

TEST(MtlxCyclesFidelity, ColouredVdfWeightKeepsEveryChannel)
{
    HdMaterialNetwork2 network;
    HdMaterialNode2 absorption;
    absorption.nodeTypeId = TfToken("ND_absorption_vdf");
    absorption.parameters[TfToken("absorption")] = VtValue(GfVec3f(1.f, 2.f, 3.f));
    HdMaterialNode2 weighed;
    weighed.nodeTypeId = TfToken("ND_multiply_vdfC");
    weighed.parameters[TfToken("in2")] = VtValue(GfVec3f(0.5f, 1.f, 0.25f));
    weighed.inputConnections[TfToken("in1")] = { HdMaterialConnection2 { SdfPath("/Mat/A"), TfToken("out") } };
    HdMaterialNode2 volume;
    volume.nodeTypeId = TfToken("ND_volume");
    volume.inputConnections[TfToken("vdf")] = { HdMaterialConnection2 { SdfPath("/Mat/M"), TfToken("out") } };
    network.nodes[SdfPath("/Mat/A")] = absorption;
    network.nodes[SdfPath("/Mat/M")] = weighed;
    network.nodes[SdfPath("/Mat/V")] = volume;
    network.terminals[TfToken("volume")] = HdMaterialConnection2 { SdfPath("/Mat/V"), TfToken("out") };
    HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &network);
    const MtlxTranslation translation = MtlxTranslator(*mtlxCyclesBackend(), MtlxLibrary::standard()).translate(&networkInterface);
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_TRUE(hasColour(translation, "cycles_absorption_volume", "color", GfVec3f(1.f - 1.f / 6.f, 1.f - 2.f / 3.f, 1.f - 1.f / 4.f)));
}
