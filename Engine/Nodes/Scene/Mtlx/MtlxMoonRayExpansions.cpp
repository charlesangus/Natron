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

#include "MtlxMoonRayExpansions.h"

#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix3f.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>

#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"

NATRON_NAMESPACE_ENTER

const char kMtlxMoonRayNoStringBinding[] = "MoonRay shader attributes take a string or a filename as a value, never from a connection";

namespace {
using Classes = std::shared_ptr<const std::set<std::string>>;

bool
isShaderType(const std::string& type)
{
    return type.size() >= 6 && type.compare(type.size() - 6, 6, "shader") == 0;
}

// What the node read, joined straight to what reads the node. An unconnected input is a value, which
// only a constant node can stand in for.
bool
expandDot(MtlxExpansion& e, const std::string& type, const Classes& classes)
{
    const MtlxNode& source = e.source();
    const auto connection = source.connections.find("in");
    if (connection != source.connections.end()) {
        e.setOutput("out", connection->second);
        return true;
    }
    const std::string nodeDef = "ND_constant_" + type;
    const auto value = source.parameters.find("in");
    if (value == source.parameters.end() || isShaderType(type) || classes->count(nodeDef) == 0) {
        return e.fail("MoonRay has no constant of type " + type + " to hold the value of a dot");
    }
    MtlxNode constant;
    constant.nodeDef = nodeDef;
    constant.category = "constant";
    constant.type = type;
    constant.parameters["value"] = value->second;
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(constant)), "out" });
    return true;
}

// MoonRay's ND_texcoord_vector2 returns (u, -v), which only a wrapping texture lookup forgives; a
// multiply by (1, -1) gives MaterialX's (u, v) to everything downstream.
bool
expandTexcoord(MtlxExpansion& e)
{
    MtlxNode texcoord = e.source();
    texcoord.connections.clear();
    texcoord.trailing.clear();
    texcoord.defaulted.clear();
    const std::string read = e.addNode("read", std::move(texcoord));
    MtlxNode flip;
    flip.nodeDef = "ND_multiply_vector2";
    flip.category = "multiply";
    flip.type = "vector2";
    flip.connections["in1"] = MtlxConnection { read, "out" };
    flip.parameters["in2"] = MtlxParameter { PXR_NS::VtValue(PXR_NS::GfVec2f(1.f, -1.f)), "vector2", std::string() };
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(flip)), "out" });
    return true;
}

bool
requireClasses(MtlxExpansion& e, const Classes& classes, const std::vector<std::string>& needed)
{
    for (const std::string& shaderClass : needed) {
        if (classes->count(shaderClass) == 0) {
            return e.fail("MoonRay computes this node with " + shaderClass + ", which is not installed");
        }
    }
    return true;
}

// The source's input as a value or a connection on another node, under another name.
void
copyInput(const MtlxNode& from, const std::string& input, MtlxNode* to, const std::string& as)
{
    const auto connection = from.connections.find(input);
    if (connection != from.connections.end()) {
        to->connections[as] = connection->second;
    }
    const auto parameter = from.parameters.find(input);
    if (parameter != from.parameters.end()) {
        to->parameters[as] = parameter->second;
    }
}

MtlxNode
helperNode(const std::string& nodeDef, const std::string& category, const std::string& type)
{
    MtlxNode node;
    node.nodeDef = nodeDef;
    node.category = category;
    node.type = type;
    return node;
}

// MoonRay has no fract shader; MaterialX defines it as in - floor(in).
bool
expandFract(MtlxExpansion& e, const std::string& type, const Classes& classes)
{
    const std::string floorClass = "ND_floor_" + type;
    const std::string subtractClass = "ND_subtract_" + type;
    if (!e.source().trailing.empty()) {
        return e.fail("input 'in' is connected to a value of several native connections");
    }
    if (!requireClasses(e, classes, { floorClass, subtractClass })) {
        return false;
    }
    MtlxNode rounded = helperNode(floorClass, "floor", type);
    copyInput(e.source(), "in", &rounded, "in");
    MtlxNode subtract = helperNode(subtractClass, "subtract", type);
    copyInput(e.source(), "in", &subtract, "in1");
    subtract.connections["in2"] = MtlxConnection { e.addNode("floor", std::move(rounded)), "out" };
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(subtract)), "out" });
    return true;
}

// Row-major, as MaterialX writes a matrix33: it multiplies a colour as a row vector, so output
// channel i is the dot product of the colour with column i.
using ColourMatrix = std::array<float, 9>;

const ColourMatrix kLinAdobeRgbToLinRec709 = { 1.39835574f, -2.50233861e-16f, 2.77555756e-17f, -0.398355744f, 1.f, -0.0429289893f, 0.f, 0.f, 1.04292899f };
const ColourMatrix kLinDisplayP3ToLinRec709 = { 1.22493029f, -0.04205868f, -0.01964128f, -0.22492968f, 1.04205894f, -0.07864794f, 0.00000006f, -0.00000001f, 1.09828925f };

// MoonRay's lin_adobergb shader returns its input and its displayp3 shaders apply the transposed
// matrix, while a matrix has no native socket to run MaterialX's own transformmatrix nodegraph. So
// the colour is decoded by an installed shader whose transfer function matches MaterialX's (none
// for the linear spaces) and then multiplied by the matrix one output channel at a time.
bool
expandColourMatrix(MtlxExpansion& e, const Classes& classes, const std::string& decodeClass, const ColourMatrix& matrix)
{
    if (!e.source().trailing.empty()) {
        return e.fail("input 'in' is connected to a value of several native connections");
    }
    std::vector<std::string> needed = { "ND_convert_color3_vector3", "ND_dotproduct_vector3", "ND_combine3_color3" };
    if (!decodeClass.empty()) {
        needed.push_back(decodeClass);
    }
    if (!requireClasses(e, classes, needed)) {
        return false;
    }
    MtlxNode convert = helperNode("ND_convert_color3_vector3", "convert", "vector3");
    if (decodeClass.empty()) {
        copyInput(e.source(), "in", &convert, "in");
    } else {
        MtlxNode decode = helperNode(decodeClass, decodeClass.substr(3, decodeClass.size() - 3 - std::string("_color3").size()), "color3");
        copyInput(e.source(), "in", &decode, "in");
        convert.connections["in"] = MtlxConnection { e.addNode("decode", std::move(decode)), "out" };
    }
    const std::string vector = e.addNode("vector", std::move(convert));
    MtlxNode combine = helperNode("ND_combine3_color3", "combine3", "color3");
    for (int channel = 0; channel < 3; ++channel) {
        MtlxNode dot = helperNode("ND_dotproduct_vector3", "dotproduct", "float");
        dot.connections["in1"] = MtlxConnection { vector, "out" };
        const PXR_NS::GfVec3f column(matrix[channel], matrix[3 + channel], matrix[6 + channel]);
        dot.parameters["in2"] = MtlxParameter { PXR_NS::VtValue(column), "vector3", std::string() };
        combine.connections["in" + std::to_string(channel + 1)] = MtlxConnection { e.addNode("channel" + std::to_string(channel), std::move(dot)), "out" };
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(combine)), "out" });
    return true;
}

// MoonRay's atan2 shaders keep the in1 (y) and in2 (x) inputs from before MaterialX named them iny
// and inx; atan2(in1, in2) is the same function.
bool
expandAtan2(MtlxExpansion& e)
{
    MtlxNode renamed = e.source();
    renamed.parameters.clear();
    renamed.connections.clear();
    renamed.defaulted.clear();
    for (const auto& names : { std::make_pair("iny", "in1"), std::make_pair("inx", "in2") }) {
        const auto parameter = e.source().parameters.find(names.first);
        if (parameter != e.source().parameters.end()) {
            renamed.parameters[names.second] = parameter->second;
        }
        const auto connection = e.source().connections.find(names.first);
        if (connection != e.source().connections.end()) {
            renamed.connections[names.second] = connection->second;
        }
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(renamed)), "out" });
    return true;
}

bool
isZero(const PXR_NS::VtValue& value)
{
    if (value.IsHolding<float>()) {
        return value.UncheckedGet<float>() == 0.f;
    }
    if (value.IsHolding<int>()) {
        return value.UncheckedGet<int>() == 0;
    }
    if (value.IsHolding<PXR_NS::GfVec2f>()) {
        return value.UncheckedGet<PXR_NS::GfVec2f>() == PXR_NS::GfVec2f(0.f);
    }
    if (value.IsHolding<PXR_NS::GfVec3f>()) {
        return value.UncheckedGet<PXR_NS::GfVec3f>() == PXR_NS::GfVec3f(0.f);
    }
    if (value.IsHolding<PXR_NS::GfVec4f>()) {
        return value.UncheckedGet<PXR_NS::GfVec4f>() == PXR_NS::GfVec4f(0.f);
    }
    return false;
}

bool
number(const PXR_NS::VtValue& value, double* out)
{
    if (value.IsHolding<float>()) {
        *out = value.UncheckedGet<float>();
        return true;
    }
    if (value.IsHolding<int>()) {
        *out = value.UncheckedGet<int>();
        return true;
    }
    return false;
}

PXR_NS::VtValue
zeroOf(const std::string& type)
{
    if (type == "vector2") {
        return PXR_NS::VtValue(PXR_NS::GfVec2f(0.f));
    }
    if (type == "vector3" || type == "color3") {
        return PXR_NS::VtValue(PXR_NS::GfVec3f(0.f));
    }
    if (type == "vector4" || type == "color4") {
        return PXR_NS::VtValue(PXR_NS::GfVec4f(0.f));
    }
    return PXR_NS::VtValue(0.f);
}

// The source node under its own shader with some of its values changed. Such a node takes one
// connection per input, as a node mapped without expand does.
bool
addAdjusted(MtlxExpansion& e, const std::function<bool(MtlxNode&)>& adjust)
{
    MtlxNode node = e.source();
    if (!node.trailing.empty()) {
        return e.fail("input '" + node.trailing.begin()->first + "' is connected to a value of several native connections");
    }
    node.defaulted.clear();
    if (!adjust(node)) {
        return false;
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(node)), "out" });
    return true;
}

// MoonRay's switch shaders stop at in5 and give in1 for any other which, where MaterialX goes on to
// in10 and gives 0 from which 10 on. A constant which is resolved here by moving what it selects
// to in1; a connected one keeps MaterialX's result only while in6 to in10 are 0 and unconnected.
bool
expandSwitch(MtlxExpansion& e)
{
    return addAdjusted(e, [&e](MtlxNode& node) {
        const auto which = node.parameters.find("which");
        int selected = 0;
        if (which != node.parameters.end()) {
            double value = 0.;
            if (!number(which->second.value, &value)) {
                return e.fail("input 'which' holds no number");
            }
            selected = (value < 1.) ? 0 : ((value < 10.) ? static_cast<int>(std::floor(value)) : 10);
        }
        if (selected >= 5) {
            const std::string input = "in" + std::to_string(selected + 1);
            node.connections.erase("in1");
            node.parameters.erase("in1");
            const auto connection = node.connections.find(input);
            const auto parameter = node.parameters.find(input);
            if (connection != node.connections.end()) {
                node.connections["in1"] = connection->second;
            } else if (parameter != node.parameters.end()) {
                node.parameters["in1"] = parameter->second;
            } else {
                node.parameters["in1"] = MtlxParameter { zeroOf(node.type), node.type, std::string() };
            }
            which->second.value = which->second.value.IsHolding<int>() ? PXR_NS::VtValue(0) : PXR_NS::VtValue(0.f);
        }
        bool selectable = false;
        for (int i = 6; i <= 10; ++i) {
            const std::string input = "in" + std::to_string(i);
            const auto parameter = node.parameters.find(input);
            selectable = selectable || node.connections.count(input) || (parameter != node.parameters.end() && !isZero(parameter->second.value));
            node.connections.erase(input);
            node.parameters.erase(input);
        }
        if (which == node.parameters.end()) {
            if (selectable) {
                return e.fail("MoonRay's switch has no in6 to in10 for a connected which to select");
            }
            e.approximate("which");
        }
        return true;
    });
}

// MoonRay's worley shaders have no style input and always give the distance style, value 0.
bool
expandNoiseStyle(MtlxExpansion& e, bool unified)
{
    return addAdjusted(e, [&e, unified](MtlxNode& node) {
        const auto style = node.parameters.find("style");
        const bool distance = !node.connections.count("style") && (style == node.parameters.end() || isZero(style->second.value));
        const auto type = node.parameters.find("type");
        const bool worley = !unified || node.connections.count("type") || (type != node.parameters.end() && type->second.value == PXR_NS::VtValue(2));
        if (worley && !distance) {
            return e.fail("MoonRay's worley noise has only the distance cell style");
        }
        node.connections.erase("style");
        node.parameters.erase("style");
        return true;
    });
}

// hdMoonray sets a Mat4f attribute only from a GfMatrix4f, while values arrive as GfMatrix4d.
bool
expandMatrix44(MtlxExpansion& e)
{
    return addAdjusted(e, [](MtlxNode& node) {
        for (auto& parameter : node.parameters) {
            if (parameter.second.value.IsHolding<PXR_NS::GfMatrix4d>()) {
                parameter.second.value = PXR_NS::VtValue(PXR_NS::GfMatrix4f(parameter.second.value.UncheckedGet<PXR_NS::GfMatrix4d>()));
            }
        }
        return true;
    });
}

template <typename MatrixD, typename MatrixF>
void
narrowMatrix(MtlxNode* node, const std::string& input)
{
    const auto matrix = node->parameters.find(input);
    if ((matrix != node->parameters.end()) && matrix->second.value.IsHolding<MatrixD>()) {
        matrix->second.value = PXR_NS::VtValue(MatrixF(matrix->second.value.UncheckedGet<MatrixD>()));
    }
}

// MaterialX transforms a vector3 by a matrix44 as the point (x, y, z, 1), and a vector2 by a matrix33
// as (x, y, 1), keeping the translation row, where MoonRay's vector3M4 and vector2M3 shaders drop it.
// Its vector4 and vector3 shaders multiply the row vector by the whole matrix, so the vector goes in
// with the extra component set to 1 and comes out with it dropped, without the homogeneous divide
// MaterialX does not do either.
bool
expandTransformMatrixVector3M4(MtlxExpansion& e, const Classes& classes)
{
    if (!e.source().trailing.empty()) {
        return e.fail("input 'in' is connected to a value of several native connections");
    }
    if (!requireClasses(e, classes, { "ND_combine2_vector4VF", "ND_transformmatrix_vector4", "ND_convert_vector4_vector3" })) {
        return false;
    }
    MtlxNode point = helperNode("ND_combine2_vector4VF", "combine2", "vector4");
    copyInput(e.source(), "in", &point, "in1");
    point.parameters["in2"] = MtlxParameter { PXR_NS::VtValue(1.f), "float", std::string() };
    MtlxNode transform = helperNode("ND_transformmatrix_vector4", "transformmatrix", "vector4");
    transform.connections["in"] = MtlxConnection { e.addNode("point", std::move(point)), "out" };
    copyInput(e.source(), "mat", &transform, "mat");
    narrowMatrix<PXR_NS::GfMatrix4d, PXR_NS::GfMatrix4f>(&transform, "mat");
    MtlxNode drop = helperNode("ND_convert_vector4_vector3", "convert", "vector3");
    drop.connections["in"] = MtlxConnection { e.addNode("transform", std::move(transform)), "out" };
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(drop)), "out" });
    return true;
}

// The vector2 is padded to (x, y, 1, 0) by a vector2 pair so no component has to be split out.
bool
expandTransformMatrixVector2M3(MtlxExpansion& e, const Classes& classes)
{
    if (!e.source().trailing.empty()) {
        return e.fail("input 'in' is connected to a value of several native connections");
    }
    if (!requireClasses(e, classes, { "ND_combine2_vector4VV", "ND_convert_vector4_vector3", "ND_transformmatrix_vector3", "ND_convert_vector3_vector2" })) {
        return false;
    }
    MtlxNode padded = helperNode("ND_combine2_vector4VV", "combine2", "vector4");
    copyInput(e.source(), "in", &padded, "in1");
    padded.parameters["in2"] = MtlxParameter { PXR_NS::VtValue(PXR_NS::GfVec2f(1.f, 0.f)), "vector2", std::string() };
    MtlxNode point = helperNode("ND_convert_vector4_vector3", "convert", "vector3");
    point.connections["in"] = MtlxConnection { e.addNode("padded", std::move(padded)), "out" };
    MtlxNode transform = helperNode("ND_transformmatrix_vector3", "transformmatrix", "vector3");
    transform.connections["in"] = MtlxConnection { e.addNode("point", std::move(point)), "out" };
    copyInput(e.source(), "mat", &transform, "mat");
    narrowMatrix<PXR_NS::GfMatrix3d, PXR_NS::GfMatrix3f>(&transform, "mat");
    MtlxNode drop = helperNode("ND_convert_vector3_vector2", "convert", "vector2");
    drop.connections["in"] = MtlxConnection { e.addNode("transform", std::move(transform)), "out" };
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(drop)), "out" });
    return true;
}

// The shader declares these inputs one component wider than the nodedef, and hdMoonray converts no
// value between widths; the extra component is one the shader never reads.
bool
expandWidened(MtlxExpansion& e, const std::vector<std::string>& inputs)
{
    return addAdjusted(e, [&inputs](MtlxNode& node) {
        for (const std::string& input : inputs) {
            const auto parameter = node.parameters.find(input);
            if (parameter == node.parameters.end()) {
                continue;
            }
            PXR_NS::VtValue& value = parameter->second.value;
            if (value.IsHolding<PXR_NS::GfVec2f>()) {
                const PXR_NS::GfVec2f v = value.UncheckedGet<PXR_NS::GfVec2f>();
                value = PXR_NS::VtValue(PXR_NS::GfVec3f(v[0], v[1], 0.f));
                parameter->second.type = "vector3";
            } else if (value.IsHolding<PXR_NS::GfVec3f>()) {
                const PXR_NS::GfVec3f v = value.UncheckedGet<PXR_NS::GfVec3f>();
                value = PXR_NS::VtValue(PXR_NS::GfVec4f(v[0], v[1], v[2], 0.f));
                parameter->second.type = "vector4";
            }
        }
        return true;
    });
}

// A value is scaled where it stands; a connection is scaled by a multiply node in front of the input.
bool
scaleInput(MtlxExpansion& e, MtlxNode& node, const std::string& input, const std::string& type, float factor, const Classes& classes)
{
    const auto connection = node.connections.find(input);
    if (connection != node.connections.end()) {
        const std::string multiply = "ND_multiply_" + type;
        if (classes->count(multiply) == 0) {
            return e.fail("input '" + input + "' is scaled by " + multiply + ", which is not installed");
        }
        MtlxNode scale;
        scale.nodeDef = multiply;
        scale.category = "multiply";
        scale.type = type;
        scale.connections["in1"] = connection->second;
        const PXR_NS::VtValue by = (type == "vector2") ? PXR_NS::VtValue(PXR_NS::GfVec2f(factor)) : PXR_NS::VtValue(factor);
        scale.parameters["in2"] = MtlxParameter { by, type, std::string() };
        connection->second = MtlxConnection { e.addNode("scale_" + input, std::move(scale)), "out" };
        return true;
    }
    const auto parameter = node.parameters.find(input);
    if (parameter == node.parameters.end()) {
        return true;
    }
    PXR_NS::VtValue& value = parameter->second.value;
    if (value.IsHolding<float>()) {
        value = PXR_NS::VtValue(value.UncheckedGet<float>() * factor);
    } else if (value.IsHolding<PXR_NS::GfVec2f>()) {
        value = PXR_NS::VtValue(value.UncheckedGet<PXR_NS::GfVec2f>() * factor);
    } else {
        return e.fail("input '" + input + "' holds no " + type);
    }
    return true;
}

// MoonRay rotates by the angle counterclockwise and MaterialX clockwise.
bool
expandRotate(MtlxExpansion& e, const Classes& classes)
{
    return addAdjusted(e, [&e, &classes](MtlxNode& node) { return scaleInput(e, node, "amount", "float", -1.f, classes); });
}

// A vector2 value is inverted where it stands; a connection is inverted by a divide node in front
// of the input, 1 / in.
bool
invertInput(MtlxExpansion& e, MtlxNode& node, const std::string& input, const Classes& classes)
{
    const auto connection = node.connections.find(input);
    if (connection != node.connections.end()) {
        const std::string divide = "ND_divide_vector2";
        if (classes->count(divide) == 0) {
            return e.fail("input '" + input + "' is inverted by " + divide + ", which is not installed");
        }
        MtlxNode invert;
        invert.nodeDef = divide;
        invert.category = "divide";
        invert.type = "vector2";
        invert.parameters["in1"] = MtlxParameter { PXR_NS::VtValue(PXR_NS::GfVec2f(1.f)), "vector2", std::string() };
        invert.connections["in2"] = connection->second;
        connection->second = MtlxConnection { e.addNode("invert_" + input, std::move(invert)), "out" };
        return true;
    }
    const auto parameter = node.parameters.find(input);
    if (parameter == node.parameters.end()) {
        return true;
    }
    if (!parameter->second.value.IsHolding<PXR_NS::GfVec2f>()) {
        return e.fail("input '" + input + "' holds no vector2");
    }
    const PXR_NS::GfVec2f v = parameter->second.value.UncheckedGet<PXR_NS::GfVec2f>();
    parameter->second.value = PXR_NS::VtValue(PXR_NS::GfVec2f(1.f / v[0], 1.f / v[1]));
    return true;
}

// MoonRay's place2d multiplies by scale, adds offset and rotates counterclockwise, where
// MaterialX's divides by scale, subtracts offset and rotates clockwise, in both operation orders.
bool
expandPlace2d(MtlxExpansion& e, const Classes& classes)
{
    return addAdjusted(e, [&e, &classes](MtlxNode& node) {
        return scaleInput(e, node, "rotate", "float", -1.f, classes) && scaleInput(e, node, "offset", "vector2", -1.f, classes)
            && invertInput(e, node, "scale", classes);
    });
}

// MoonRay centres the leaves on half the center input.
bool
expandCloverleaf(MtlxExpansion& e, const Classes& classes)
{
    return addAdjusted(e, [&e, &classes](MtlxNode& node) { return scaleInput(e, node, "center", "vector2", 2.f, classes); });
}

template <typename Map>
void
swapEntries(Map& map, const std::string& a, const std::string& b)
{
    auto first = map.extract(a);
    auto second = map.extract(b);
    if (first) {
        first.key() = b;
        map.insert(std::move(first));
    }
    if (second) {
        second.key() = a;
        map.insert(std::move(second));
    }
}

// MoonRay's ramps and splits give their top values at v = 0, where MaterialX gives the bottom ones.
bool
expandTopBottom(MtlxExpansion& e, const std::vector<std::pair<std::string, std::string>>& pairs)
{
    return addAdjusted(e, [&pairs](MtlxNode& node) {
        for (const auto& pair : pairs) {
            swapEntries(node.parameters, pair.first, pair.second);
            swapEntries(node.connections, pair.first, pair.second);
        }
        return true;
    });
}

bool
hasMatrix44Input(const MaterialX::NodeDefPtr& nodeDef)
{
    for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
        if (input->getType() == "matrix44") {
            return true;
        }
    }
    return false;
}
} // anon namespace

void
mapMtlxMoonRayExpansions(MtlxBackend& backend, const std::set<std::string>& shaderClasses)
{
    const Classes classes = std::make_shared<const std::set<std::string>>(shaderClasses);
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string type = nodeDef->getType();
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        const std::string category = nodeDef->getNodeString();
        const bool installed = classes->count(name) != 0;
        MtlxNodeMapping mapping;
        if (type == "string" || type == "filename") {
            mapping.expand = [](MtlxExpansion& e) { return e.fail(kMtlxMoonRayNoStringBinding); };
        } else if (category == "dot") {
            mapping.expand = [type, classes](MtlxExpansion& e) { return expandDot(e, type, classes); };
        } else if (category == "fract" && !installed) {
            mapping.expand = [type, classes](MtlxExpansion& e) { return expandFract(e, type, classes); };
        } else if (name == "ND_lin_adobergb_to_lin_rec709_color3") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandColourMatrix(e, classes, std::string(), kLinAdobeRgbToLinRec709); };
        } else if (name == "ND_adobergb_to_lin_rec709_color3") {
            // MoonRay's own shader does MaterialX's clamp and 563/256 gamma, only its matrix is missing.
            mapping.target = name;
            mapping.expand = [classes, name](MtlxExpansion& e) { return expandColourMatrix(e, classes, name, kLinAdobeRgbToLinRec709); };
        } else if (name == "ND_lin_displayp3_to_lin_rec709_color3") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandColourMatrix(e, classes, std::string(), kLinDisplayP3ToLinRec709); };
        } else if (name == "ND_srgb_displayp3_to_lin_rec709_color3") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) {
                return expandColourMatrix(e, classes, "ND_srgb_texture_to_lin_rec709_color3", kLinDisplayP3ToLinRec709);
            };
        } else if (name == "ND_transformmatrix_vector3M4") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandTransformMatrixVector3M4(e, classes); };
        } else if (name == "ND_transformmatrix_vector2M3") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandTransformMatrixVector2M3(e, classes); };
        } else if (!installed) {
            continue;
        } else if (category == "atan2") {
            mapping.target = name;
            mapping.expand = expandAtan2;
        } else if (name == "ND_texcoord_vector2") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) {
                if (!requireClasses(e, classes, { "ND_multiply_vector2" })) {
                    return false;
                }
                return expandTexcoord(e);
            };
        } else if (category == "switch") {
            mapping.target = name;
            mapping.expand = expandSwitch;
        } else if (category == "worleynoise2d" || category == "worleynoise3d" || category == "unifiednoise2d" || category == "unifiednoise3d") {
            const bool unified = category.compare(0, 7, "unified") == 0;
            mapping.target = name;
            mapping.expand = [unified](MtlxExpansion& e) { return expandNoiseStyle(e, unified); };
        } else if (name == "ND_hsvadjust_color4") {
            mapping.target = name;
            mapping.expand = [](MtlxExpansion& e) { return expandWidened(e, { "amount" }); };
        } else if (name == "ND_mix_vector2_vector2") {
            mapping.target = name;
            mapping.expand = [](MtlxExpansion& e) { return expandWidened(e, { "fg", "bg", "mix" }); };
        } else if (category == "rotate2d" || category == "rotate3d") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandRotate(e, classes); };
        } else if (category == "place2d") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandPlace2d(e, classes); };
        } else if (category == "cloverleaf") {
            mapping.target = name;
            mapping.expand = [classes](MtlxExpansion& e) { return expandCloverleaf(e, classes); };
        } else if (category == "ramptb" || category == "splittb") {
            mapping.target = name;
            mapping.expand = [](MtlxExpansion& e) { return expandTopBottom(e, { { "valuet", "valueb" } }); };
        } else if (category == "ramp4") {
            mapping.target = name;
            mapping.expand = [](MtlxExpansion& e) { return expandTopBottom(e, { { "valuetl", "valuebl" }, { "valuetr", "valuebr" } }); };
        } else if (hasMatrix44Input(nodeDef)) {
            mapping.target = name;
            mapping.expand = expandMatrix44;
        } else if (category == "inside" || category == "outside") {
            // MoonRay's inside shader keeps what lies outside the mask and its outside shader what
            // lies inside, the reverse of MaterialX.
            const std::string swapped = "ND_" + std::string(category == "inside" ? "outside" : "inside") + name.substr(3 + category.size());
            if (classes->count(swapped) == 0) {
                mapping.expand = [swapped](MtlxExpansion& e) { return e.fail("MoonRay computes this node with " + swapped + ", which is not installed"); };
            }
            mapping.target = swapped;
        } else {
            continue;
        }
        backend.map(name, std::move(mapping));
    }
}

NATRON_NAMESPACE_EXIT
