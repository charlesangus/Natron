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

#include <memory>
#include <utility>

#include <pxr/base/gf/vec2f.h>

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
} // anon namespace

void
mapMtlxMoonRayExpansions(MtlxBackend& backend, const std::set<std::string>& shaderClasses)
{
    const Classes classes = std::make_shared<const std::set<std::string>>(shaderClasses);
    for (const MaterialX::NodeDefPtr& nodeDef : MtlxLibrary::standard().document()->getNodeDefs()) {
        const std::string type = nodeDef->getType();
        const std::string name = nodeDef->getQualifiedName(nodeDef->getName());
        MtlxNodeMapping mapping;
        if (type == "string" || type == "filename") {
            mapping.expand = [](MtlxExpansion& e) { return e.fail(kMtlxMoonRayNoStringBinding); };
        } else if (nodeDef->getNodeString() == "dot") {
            mapping.expand = [type, classes](MtlxExpansion& e) { return expandDot(e, type, classes); };
        } else if (nodeDef->getNodeString() == "atan2" && classes->count(name) != 0) {
            mapping.target = name;
            mapping.expand = expandAtan2;
        } else if (name == "ND_texcoord_vector2" && classes->count(name) != 0 && classes->count("ND_multiply_vector2") != 0) {
            mapping.target = name;
            mapping.expand = expandTexcoord;
        } else {
            continue;
        }
        backend.map(name, std::move(mapping));
    }
}

NATRON_NAMESPACE_EXIT
