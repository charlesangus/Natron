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

#include "MtlxMoonRayBackend.h"

#include <cstdlib>
#include <utility>
#include <vector>

#include <QDir>
#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXMOONRAYBACKEND_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXMOONRAYBACKEND_CPP_RESTORE_EMIT
#undef NATRON_MTLXMOONRAYBACKEND_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

const char kMtlxMoonRayRenderer[] = "Moonray";
const char kMtlxMoonRayContext[] = "moonray";
const char kMtlxMoonRayMaterial[] = "DwaBaseMaterial";

namespace {
// Their nodegraphs reduce to a pass-through, so inlining them would translate silently into the
// wrong look, and MoonRay maps cannot sample their neighbours to run them as they are.
const char* const kRejectedCategories[] = { "blur", "heighttonormal" };

const char kMultiplyColourByFloat[] = "ND_multiply_color3FA";

MtlxParameter
parameter(VtValue value, const char* type)
{
    return MtlxParameter { std::move(value), type, std::string() };
}

MtlxNode
materialNode()
{
    MtlxNode node;
    node.nodeDef = kMtlxMoonRayMaterial;
    node.category = kMtlxMoonRayMaterial;
    node.type = "surfaceshader";
    return node;
}

bool
rejectedClass(const std::string& name)
{
    for (const char* category : kRejectedCategories) {
        const std::string prefix = std::string("ND_") + category + '_';
        if (name.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    return false;
}

// A surface input: its connection when it is connected, else the value its parameter holds.
struct Input {
    bool connected = false;
    MtlxConnection connection;
    VtValue value;
};

Input
input(const MtlxExpansion& e, const char* name)
{
    Input result;
    const MtlxNode& source = e.source();
    const auto connection = source.connections.find(name);
    if (connection != source.connections.end()) {
        result.connected = true;
        result.connection = connection->second;
        return result;
    }
    const auto found = source.parameters.find(name);
    if (found != source.parameters.end()) {
        result.value = found->second.value;
    }
    return result;
}

void
assign(MtlxNode& node, const char* attribute, const Input& value, const char* type)
{
    if (value.connected) {
        node.connections[attribute] = value.connection;
    } else if (!value.value.IsEmpty()) {
        node.parameters[attribute] = parameter(value.value, type);
    }
}

enum class Conversion {
    Direct,
    Computed,
    Dropped
};

struct SurfaceInput {
    const char* input;
    const char* attribute;
    const char* type;
    Conversion conversion;
    bool approximate;
};

using SurfaceTable = std::vector<SurfaceInput>;

SurfaceTable
standardSurfaceTable()
{
    return {
        { "base", "albedo", "float", Conversion::Computed, false },
        { "base_color", "albedo", "color3", Conversion::Computed, false },
        { "metalness", "metallic", "float", Conversion::Direct, false },
        { "specular", "specular", "float", Conversion::Direct, false },
        { "specular_roughness", "roughness", "float", Conversion::Direct, false },
        { "specular_IOR", "refractive_index", "float", Conversion::Direct, false },
        { "diffuse_roughness", "", "float", Conversion::Dropped, true },
        { "specular_color", "", "color3", Conversion::Dropped, true },
        { "specular_anisotropy", "", "float", Conversion::Dropped, true },
        { "specular_rotation", "", "float", Conversion::Dropped, true },
        { "transmission", "", "float", Conversion::Dropped, true },
        { "transmission_color", "", "color3", Conversion::Dropped, true },
        { "transmission_depth", "", "float", Conversion::Dropped, true },
        { "transmission_scatter", "", "color3", Conversion::Dropped, true },
        { "transmission_scatter_anisotropy", "", "float", Conversion::Dropped, true },
        { "transmission_dispersion", "", "float", Conversion::Dropped, true },
        { "transmission_extra_roughness", "", "float", Conversion::Dropped, true },
        { "subsurface", "", "float", Conversion::Dropped, true },
        { "subsurface_color", "", "color3", Conversion::Dropped, true },
        { "subsurface_radius", "", "color3", Conversion::Dropped, true },
        { "subsurface_scale", "", "float", Conversion::Dropped, true },
        { "subsurface_anisotropy", "", "float", Conversion::Dropped, true },
        { "sheen", "", "float", Conversion::Dropped, true },
        { "sheen_color", "", "color3", Conversion::Dropped, true },
        { "sheen_roughness", "", "float", Conversion::Dropped, true },
        { "coat", "", "float", Conversion::Dropped, true },
        { "coat_color", "", "color3", Conversion::Dropped, true },
        { "coat_roughness", "", "float", Conversion::Dropped, true },
        { "coat_anisotropy", "", "float", Conversion::Dropped, true },
        { "coat_rotation", "", "float", Conversion::Dropped, true },
        { "coat_IOR", "", "float", Conversion::Dropped, true },
        { "coat_affect_color", "", "float", Conversion::Dropped, true },
        { "coat_affect_roughness", "", "float", Conversion::Dropped, true },
        { "thin_film_thickness", "", "float", Conversion::Dropped, true },
        { "thin_film_IOR", "", "float", Conversion::Dropped, true },
        { "emission", "", "float", Conversion::Dropped, true },
        { "emission_color", "", "color3", Conversion::Dropped, true },
        { "opacity", "", "color3", Conversion::Dropped, true },
        { "thin_walled", "", "boolean", Conversion::Dropped, true },
        // Connected to the shading frame by default, so they are only noted when authored.
        { "normal", "", "vector3", Conversion::Dropped, false },
        { "tangent", "", "vector3", Conversion::Dropped, false },
        { "coat_normal", "", "vector3", Conversion::Dropped, false },
    };
}

void
applyDirect(MtlxExpansion& e, MtlxNode& node, const SurfaceTable& table)
{
    for (const SurfaceInput& row : table) {
        if (row.conversion == Conversion::Direct) {
            assign(node, row.attribute, input(e, row.input), row.type);
        }
    }
}

void
noteAuthoredGeometry(MtlxExpansion& e, const SurfaceTable& table)
{
    const MtlxNode& source = e.source();
    for (const SurfaceInput& row : table) {
        if (row.conversion != Conversion::Dropped || row.approximate) {
            continue;
        }
        if (source.connections.count(row.input) && !source.defaulted.count(row.input)) {
            e.approximate(row.input);
        }
    }
}

bool
weighted(MtlxExpansion& e, const char* suffix, const Input& colour, const Input& weight, bool canMultiply, Input* result)
{
    const bool unitWeight = !weight.connected && weight.value.IsHolding<float>() && weight.value.UncheckedGet<float>() == 1.f;
    if (!colour.connected && !weight.connected) {
        if (!colour.value.IsHolding<GfVec3f>() || !weight.value.IsHolding<float>()) {
            return e.fail("a weighted colour is not a color3 and a float");
        }
        result->value = VtValue(colour.value.UncheckedGet<GfVec3f>() * weight.value.UncheckedGet<float>());
        return true;
    }
    if (unitWeight) {
        *result = colour;
        return true;
    }
    if (!canMultiply) {
        return e.fail(std::string("MoonRay has no ") + kMultiplyColourByFloat + " shader to weight a connected colour");
    }
    MtlxNode multiply;
    multiply.nodeDef = kMultiplyColourByFloat;
    multiply.category = "multiply";
    multiply.type = "color3";
    assign(multiply, "in1", colour, "color3");
    assign(multiply, "in2", weight, "float");
    result->connected = true;
    result->connection = MtlxConnection { e.addNode(suffix, std::move(multiply)), "out" };
    return true;
}

bool
expandStandardSurface(MtlxExpansion& e, bool canMultiply)
{
    const SurfaceTable table = standardSurfaceTable();
    MtlxNode material = materialNode();
    applyDirect(e, material, table);
    noteAuthoredGeometry(e, table);

    Input albedo;
    if (!weighted(e, "albedo", input(e, "base_color"), input(e, "base"), canMultiply, &albedo)) {
        return false;
    }
    assign(material, "albedo", albedo, "color3");
    assign(material, "metallic_color", albedo, "color3");

    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(material)), "out" });
    return true;
}

void
mapSurface(MtlxBackend& backend, const char* nodeDef, const SurfaceTable& table, MtlxExpandFn expand)
{
    MtlxNodeMapping surface;
    surface.direct = true;
    surface.expand = std::move(expand);
    for (const SurfaceInput& row : table) {
        MtlxInputMapping mapping;
        mapping.approximate = row.approximate;
        surface.inputs[row.input] = mapping;
    }
    backend.map(nodeDef, std::move(surface));
}

void
mapSurfaces(MtlxBackend& backend, bool canMultiply)
{
    const SurfaceTable standard = standardSurfaceTable();
    const auto expand = [canMultiply](MtlxExpansion& e) { return expandStandardSurface(e, canMultiply); };
    mapSurface(backend, "ND_standard_surface_surfaceshader", standard, expand);
    mapSurface(backend, "ND_standard_surface_surfaceshader_100", standard, expand);
}

// The surface constructor is kept whole so that the translator still walks into its BSDF input and
// reports the first closure there, which says more than the constructor would. It never expands:
// only directly mapped surfaces reach MoonRay.
void
mapSurfaceConstructor(MtlxBackend& backend)
{
    MtlxNodeMapping surface;
    surface.direct = true;
    surface.expand = [](MtlxExpansion& e) { return e.fail("MoonRay has no closure shaders to build a surface from"); };
    backend.map("ND_surface", std::move(surface));
}

MtlxNetwork
fallbackNetwork()
{
    const GfVec3f colour = MtlxBackend::fallbackColour();
    MtlxNode node = materialNode();
    node.parameters["show_diffuse"] = parameter(VtValue(false), "boolean");
    node.parameters["show_specular"] = parameter(VtValue(false), "boolean");
    node.parameters["show_emission"] = parameter(VtValue(true), "boolean");
    node.parameters["albedo"] = parameter(VtValue(GfVec3f(0.f)), "color3");
    node.parameters["emission"] = parameter(VtValue(colour), "color3");
    MtlxNetwork network;
    network.nodes["Fallback"] = std::move(node);
    network.terminals["surface"] = MtlxConnection { "Fallback", "out" };
    return network;
}
} // anon namespace

std::set<std::string>
mtlxMoonRayShaderClasses(const std::string& searchPath)
{
    std::set<std::string> classes;
    const QStringList directories = QString::fromStdString(searchPath).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    const QString suffix = QString::fromUtf8(".so");
    for (const QString& directory : directories) {
        const QStringList files = QDir(directory).entryList(QStringList(QString::fromUtf8("ND_*.so")), QDir::Files | QDir::Readable);
        for (const QString& file : files) {
            const std::string name = file.left(file.size() - suffix.size()).toStdString();
            if (!rejectedClass(name)) {
                classes.insert(name);
            }
        }
    }
    return classes;
}

const std::set<std::string>&
mtlxMoonRayInstalledShaderClasses()
{
    static const std::set<std::string> classes = []() {
        const char* path = std::getenv("RDL2_DSO_PATH");
        return mtlxMoonRayShaderClasses(path ? std::string(path) : std::string());
    }();
    return classes;
}

std::shared_ptr<const MtlxBackend>
mtlxMoonRayBackend(const std::set<std::string>& shaderClasses)
{
    std::shared_ptr<MtlxBackend> backend = std::make_shared<MtlxBackend>(kMtlxMoonRayContext);
    for (const std::string& shaderClass : shaderClasses) {
        MtlxNodeMapping atomic;
        atomic.target = shaderClass;
        backend->map(shaderClass, std::move(atomic));
    }
    for (const char* category : kRejectedCategories) {
        backend->reject(category);
    }
    // After the atomic classes, so a surface keeps its direct mapping even if a DSO shares its name.
    mapSurfaces(*backend, shaderClasses.count(kMultiplyColourByFloat) != 0);
    mapSurfaceConstructor(*backend);
    backend->setTerminal(MtlxTerminal::Surface, "surface");
    backend->setFallback(fallbackNetwork());
    return backend;
}

void
registerMtlxMoonRayBackend()
{
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(mtlxMoonRayInstalledShaderClasses());
    MtlxSceneIndex::registerBackend(kMtlxMoonRayRenderer, [backend]() { return backend; });
}

NATRON_NAMESPACE_EXIT
