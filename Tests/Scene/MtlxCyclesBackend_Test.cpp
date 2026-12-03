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

#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetwork2Interface.h>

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

namespace {
const int kSize = 32;
const char* const kCamera = "/World/Cam";

const char* const kStage = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 0.01\n    upAxis = \"Y\"\n)\n\n"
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
        { "rotate2d vector2",
          constantNode("V", "vector2", "1, 0") + "  <rotate2d name=\"Turned\" type=\"vector2\">\n" + link("in", "vector2", "V") + attr("amount", "float", "90") + "  </rotate2d>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector2", "Turned") + attr("in2", "vector2", "0.25, 0.5") + "  </dotproduct>\n",
          "float",
          { 0.5f, 0.5f, 0.5f },
          false },
        { "rotate3d vector3",
          constantNode("V", "vector3", "1, 0, 0") + "  <rotate3d name=\"Turned\" type=\"vector3\">\n" + link("in", "vector3", "V") + attr("amount", "float", "90") + attr("axis", "vector3", "0, 0, 1") + "  </rotate3d>\n"
              + "  <dotproduct name=\"N\" type=\"float\">\n" + link("in1", "vector3", "Turned") + attr("in2", "vector3", "0.25, 0.5, 0.75") + "  </dotproduct>\n",
          "float",
          { 0.5f, 0.5f, 0.5f },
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
          const std::map<std::string, VtValue>& values)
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
    surface.inputConnections[TfToken("emission")] = { HdMaterialConnection2 { SdfPath("/Mat/N"), TfToken("out") } };
    network.nodes[SdfPath("/Mat/Surface")] = surface;
    network.terminals[TfToken("surface")] = HdMaterialConnection2 { SdfPath("/Mat/Surface"), TfToken("out") };

    return network;
}

MtlxTranslation
translate(const std::string& nodeDef,
          const std::map<std::string, VtValue>& values)
{
    HdMaterialNetwork2 network = networkOf(nodeDef, values);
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

const std::set<std::string>&
familyCategories()
{
    static const std::set<std::string> names = {
        "add", "subtract", "multiply", "divide", "modulo", "power", "min", "max", "absval", "floor", "ceil", "round",
        "sign", "fract", "sin", "cos", "tan", "asin", "acos", "atan2", "sqrt", "ln", "exp", "clamp", "invert",
        "smoothstep", "normalize", "magnitude", "dotproduct", "crossproduct", "rotate2d", "rotate3d",
        "transformpoint", "transformvector", "transformnormal", "transformmatrix", "determinant", "invertmatrix",
        "transpose", "creatematrix", "ifgreater", "ifgreatereq", "ifequal", "switch"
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

TEST(MtlxCyclesMath, ConstantSwitchFoldsToTheChosenInput)
{
    const MtlxTranslation translation = translate("ND_switch_float", { { "in1", VtValue(0.1f) }, { "in2", VtValue(0.2f) }, { "which", VtValue(1.f) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_EQ(0, countNodes(translation, "cycles_math"));
}

TEST(MtlxCyclesMath, ConstantMatrixTransformUsesVectorMath)
{
    const GfMatrix4d shift(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.1, 0.2, 0.3, 1);
    const MtlxTranslation translation = translate("ND_transformmatrix_vector3M4", { { "in", VtValue(GfVec3f(1.f, 2.f, 3.f)) }, { "mat", VtValue(shift) } });
    ASSERT_TRUE(translation.translated()) << describe(translation);
    EXPECT_GT(countNodes(translation, "cycles_vector_math"), 0);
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
        const QString mtlx = dir + QString::fromUtf8("/material.mtlx");
        ++_files;
        if (!_dir.isValid() || !write(stage, kStage) || !write(mtlx, document)) {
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
    for (const Family& family : families()) {
        std::vector<float> pixels;
        NodePtr render;
        ASSERT_TRUE(renderMaterial(emissionDocument(family), &pixels, &render)) << family.name;
        EXPECT_FALSE(render->hasPersistentMessage()) << family.name;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(family.expected[c], pixels[centre + c], 1e-4f) << family.name << " channel " << c;
        }
    }
}
