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

#include "ShaderManifest.h"

#include "Global/FloatingPointExceptions.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>

#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kRendererCycles = kShaderTargetCycles;
const char* const kRendererMoonRay = kShaderTargetMoonRay;
const char* const kRendererPreview = kShaderTargetPreview;
const char* const kRendererKernel = kKernelTarget;

// Attributes no group lists go on this page, or on kControlsPage when the node has no groups.
const char* const kOtherPage = "Other";
const char* const kControlsPage = "Controls";
// tools/shaders/audit_shader_nodes.py reads this sentence into the generated node docs.
const char* const kCoordinateSystemHint = "The name of a coordinate system bound to the geometry (UsdShadeCoordSysAPI): its prim's "
                                          "transform gives the space, and a camera prim also gives the projection.";

const std::map<std::string, PortTypeClass>&
cyclesTypeTable()
{
    static const std::map<std::string, PortTypeClass> table = {
        { "float", PortTypeClass::Float },
        { "int", PortTypeClass::Int },
        { "boolean", PortTypeClass::Int },
        { "enum", PortTypeClass::Int },
        { "vector", PortTypeClass::Vector3 },
        { "point", PortTypeClass::Point },
        { "normal", PortTypeClass::Normal },
        { "color", PortTypeClass::Color },
        { "string", PortTypeClass::String },
        { "closure", PortTypeClass::Closure },
        { "array_float", PortTypeClass::Float },
        { "array_color", PortTypeClass::Color },
        { "array_vector", PortTypeClass::Vector3 },
        { "array_int", PortTypeClass::Int },
        { "transform", PortTypeClass::Custom },
    };

    return table;
}

// An object attribute or output's type is its interface, when it has one.
const std::map<std::string, PortTypeClass>&
moonRayTypeTable()
{
    static const std::map<std::string, PortTypeClass> table = {
        { "Float", PortTypeClass::Float },
        { "Int", PortTypeClass::Int },
        { "Bool", PortTypeClass::Int },
        { "Rgb", PortTypeClass::Color },
        { "Vec3f", PortTypeClass::Vector3 },
        { "Vec3d", PortTypeClass::Vector3 },
        { "String", PortTypeClass::String },
        { "Vec2f", PortTypeClass::Custom },
        { "Mat4d", PortTypeClass::Custom },
        { "FloatVector", PortTypeClass::Custom },
        { "IntVector", PortTypeClass::Custom },
        { "RgbVector", PortTypeClass::Custom },
        { "Map", PortTypeClass::Texture },
        { "Material", PortTypeClass::Closure },
        { "DwaBase", PortTypeClass::Closure },
        { "DwaBaseLayerable", PortTypeClass::Closure },
        { "DwaBaseHairLayerable", PortTypeClass::Closure },
        { "Displacement", PortTypeClass::Displacement },
    };

    return table;
}

// USD's own value type names. A surface's outputs are terminals, which only a material output reads.
const std::map<std::string, PortTypeClass>&
previewTypeTable()
{
    static const std::map<std::string, PortTypeClass> table = {
        { "float", PortTypeClass::Float },
        { "int", PortTypeClass::Int },
        { "color3f", PortTypeClass::Color },
        { "float3", PortTypeClass::Vector3 },
        { "vector3f", PortTypeClass::Vector3 },
        { "normal3f", PortTypeClass::Normal },
        { "point3f", PortTypeClass::Point },
        { "string", PortTypeClass::String },
        { "asset", PortTypeClass::String },
        { "float2", PortTypeClass::Custom },
        { "float4", PortTypeClass::Custom },
        { "token", PortTypeClass::Custom },
        { "terminal", PortTypeClass::Closure },
    };

    return table;
}

const std::map<std::string, PortTypeClass>&
typeTableOf(const std::string& renderer)
{
    if (renderer == kRendererCycles) {
        return cyclesTypeTable();
    }
    if (renderer == kRendererKernel) {
        return kernelPortTypeTable();
    }

    return (renderer == kRendererPreview) ? previewTypeTable() : moonRayTypeTable();
}

std::string
rendererLabel(const std::string& renderer)
{
    if (renderer == kRendererCycles) {
        return "Cycles";
    }
    if (renderer == kRendererKernel) {
        return "Kernel";
    }

    return (renderer == kRendererPreview) ? "USD Preview" : "MoonRay";
}

PortTypeClass
typeClassOf(const std::map<std::string, PortTypeClass>& table,
            const std::string& type)
{
    const std::map<std::string, PortTypeClass>::const_iterator it = table.find(type);

    return (it == table.end()) ? PortTypeClass::Custom : it->second;
}

const std::map<std::string, std::string>&
acronyms()
{
    static const std::map<std::string, std::string> words = {
        { "ao", "AO" },
        { "aov", "AOV" },
        { "aovs", "AOVs" },
        { "brdf", "BRDF" },
        { "bsdf", "BSDF" },
        { "bssrdf", "BSSRDF" },
        { "cpu", "CPU" },
        { "ggx", "GGX" },
        { "gpu", "GPU" },
        { "hdr", "HDR" },
        { "hdri", "HDRI" },
        { "hsl", "HSL" },
        { "hsv", "HSV" },
        { "id", "ID" },
        { "ids", "IDs" },
        { "ies", "IES" },
        { "ior", "IOR" },
        { "lod", "LOD" },
        { "ndf", "NDF" },
        { "osl", "OSL" },
        { "rgb", "RGB" },
        { "rgba", "RGBA" },
        { "srgb", "sRGB" },
        { "sss", "SSS" },
        { "udim", "UDIM" },
        { "uv", "UV" },
        { "uvw", "UVW" },
        { "xyz", "XYZ" },
    };

    return words;
}

std::string
toStd(const QString& text)
{
    return text.toStdString();
}

std::string
toStd(const QJsonValue& value)
{
    return value.toString().toStdString();
}

std::string
formatNumber(double value)
{
    std::ostringstream out;

    out << value;

    return out.str();
}

// The values of a number, a bool or a (nested) array of them, flattened.
std::vector<double>
numbers(const QJsonValue& value)
{
    std::vector<double> ret;

    if (value.isArray()) {
        for (const QJsonValue& item : value.toArray()) {
            const std::vector<double> inner = numbers(item);
            ret.insert(ret.end(), inner.begin(), inner.end());
        }
    } else if (value.isBool()) {
        ret.push_back(value.toBool() ? 1. : 0.);
    } else if (value.isDouble()) {
        ret.push_back(value.toDouble());
    }

    return ret;
}

// One row per line: each element of the array, its values space separated.
std::string
tableText(const QJsonValue& value)
{
    std::string ret;

    for (const QJsonValue& row : value.toArray()) {
        std::string line;
        for (double number : numbers(row)) {
            if (!line.empty()) {
                line += ' ';
            }
            line += formatNumber(number);
        }
        if (!ret.empty()) {
            ret += '\n';
        }
        ret += line;
    }

    return ret;
}

// A default as a tooltip shows it: an enum's name, a string, on or off, or its numbers.
std::string
defaultDescription(const QJsonValue& value)
{
    if (value.isString()) {
        return toStd(value);
    }
    if (value.isBool()) {
        return value.toBool() ? "on" : "off";
    }
    std::string ret;
    for (double number : numbers(value)) {
        if (!ret.empty()) {
            ret += ' ';
        }
        ret += formatNumber(number);
    }

    return ret;
}

// An array default as curves: its elements, each a number or one per dimension, spaced evenly
// over [0, 1]. An empty array leaves the identity curves.
std::vector<std::vector<NetworkCurvePoint>>
sampledCurves(const QJsonValue& value,
              int dimensions)
{
    const QJsonArray samples = value.toArray();
    std::vector<std::vector<NetworkCurvePoint>> ret;

    if (samples.isEmpty()) {
        return ret;
    }
    ret.resize(dimensions);
    for (int i = 0; i < samples.size(); ++i) {
        std::vector<double> values = numbers(samples[i]);
        values.resize(dimensions, values.empty() ? 0. : values.back());
        for (int d = 0; d < dimensions; ++d) {
            NetworkCurvePoint point;
            point.x = (samples.size() == 1) ? 0. : (double)i / (samples.size() - 1);
            point.y = values[d];
            ret[d].push_back(point);
        }
    }

    return ret;
}

// A ramp's interpolation code as a control point's. The two exponential codes (2 and 3) have no
// curve interpolation; the nearest, linear, stands in.
KeyframeTypeEnum
rampInterpolation(int code)
{
    switch (code) {
    case 0:
        return eKeyframeTypeConstant;
    case 4:
        return eKeyframeTypeSmooth;
    case 5:
        return eKeyframeTypeCatmullRom;
    case 6:
        return eKeyframeTypeCubic;
    default:
        return eKeyframeTypeLinear;
    }
}

void
setDimensions(NetworkAttribute* attribute,
              NetworkKnobKind knob,
              int dimensions,
              const QJsonValue& value,
              std::vector<std::string> names = std::vector<std::string>())
{
    attribute->knob = knob;
    attribute->dimensions = dimensions;
    attribute->defaults = numbers(value);
    attribute->defaults.resize(dimensions, 0.);
    attribute->dimensionNames = names;
}

const std::vector<std::string>&
xyz()
{
    static const std::vector<std::string> names = { "x", "y", "z" };

    return names;
}

const std::vector<std::string>&
rgb()
{
    static const std::vector<std::string> names = { "r", "g", "b" };

    return names;
}

bool
mapCyclesAttribute(const QJsonObject& json,
                   NetworkAttribute* attribute,
                   std::string* error)
{
    const std::string type = toStd(json.value(QLatin1String("type")));
    const QJsonValue value = json.value(QLatin1String("default"));

    if (type == "float") {
        setDimensions(attribute, NetworkKnobKind::Double, 1, value);
    } else if (type == "int") {
        setDimensions(attribute, NetworkKnobKind::Int, 1, value);
    } else if (type == "boolean") {
        setDimensions(attribute, NetworkKnobKind::Bool, 1, value);
    } else if (type == "enum") {
        attribute->knob = NetworkKnobKind::Choice;
        const std::string defaultName = toStd(value);
        for (const QJsonValue& item : json.value(QLatin1String("enum")).toArray()) {
            const QJsonObject option = item.toObject();
            NetworkChoice choice;
            choice.id = toStd(option.value(QLatin1String("name")));
            choice.label = shaderChoiceLabel(choice.id);
            choice.value = formatNumber(option.value(QLatin1String("value")).toDouble());
            if (choice.id == defaultName) {
                attribute->defaultChoice = (int)attribute->choices.size();
            }
            attribute->choices.push_back(choice);
        }
    } else if ((type == "vector") || (type == "point") || (type == "normal")) {
        setDimensions(attribute, NetworkKnobKind::Double, 3, value, xyz());
    } else if (type == "color") {
        setDimensions(attribute, NetworkKnobKind::Color, 3, value, rgb());
    } else if (type == "string") {
        attribute->knob = NetworkKnobKind::String;
        attribute->defaultText = toStd(value);
    } else if (type == "closure") {
        attribute->knob = NetworkKnobKind::None;
    } else if (type == "array_float") {
        attribute->knob = NetworkKnobKind::Parametric;
        attribute->dimensions = 1;
        attribute->curves = sampledCurves(value, 1);
    } else if (type == "array_color") {
        attribute->knob = NetworkKnobKind::Parametric;
        attribute->dimensions = 3;
        attribute->dimensionNames = rgb();
        attribute->curves = sampledCurves(value, 3);
    } else if (type == "array_vector") {
        attribute->knob = NetworkKnobKind::Parametric;
        attribute->dimensions = 3;
        attribute->dimensionNames = xyz();
        attribute->curves = sampledCurves(value, 3);
    } else if (type == "array_int") {
        attribute->knob = NetworkKnobKind::Table;
        attribute->defaultText = tableText(value);
    } else if (type == "transform") {
        setDimensions(attribute, NetworkKnobKind::Double, 12, value);
    } else {
        *error = "attribute " + attribute->name + " has the unknown type " + type;

        return false;
    }
    attribute->port.type = type;
    attribute->port.typeClass = typeClassOf(cyclesTypeTable(), type);
    attribute->hint = toStd(json.value(QLatin1String("ui_name"))) + "\n\nType: " + type;
    const std::string defaultText = defaultDescription(value);
    if (!defaultText.empty()) {
        attribute->hint += "\nDefault: " + defaultText;
    }

    return true;
}

bool
mapMoonRayAttribute(const QJsonObject& json,
                    NetworkAttribute* attribute,
                    std::string* error)
{
    const std::string type = toStd(json.value(QLatin1String("type")));
    const QJsonValue value = json.value(QLatin1String("default"));
    const QJsonArray choices = json.value(QLatin1String("enum")).toArray();
    const QJsonObject structure = json.value(QLatin1String("structure")).toObject();
    const std::string structureType = toStd(structure.value(QLatin1String("type")));

    if ((structureType == "ramp_color") || (structureType == "ramp_float")) {
        // The ramp's arrays are filled in once all of them are read; see rampCurves().
        attribute->knob = NetworkKnobKind::Parametric;
        attribute->ramp = toStd(structure.value(QLatin1String("name")));
        attribute->rampArray = toStd(structure.value(QLatin1String("path")));
        if (attribute->ramp.empty()) {
            *error = "attribute " + attribute->name + " belongs to a ramp with no name";

            return false;
        }
        if (structureType == "ramp_color") {
            attribute->dimensions = 3;
            attribute->dimensionNames = rgb();
        } else {
            attribute->dimensions = 1;
        }
    } else if (type == "Float") {
        setDimensions(attribute, NetworkKnobKind::Double, 1, value);
    } else if ((type == "Int") && !choices.isEmpty()) {
        attribute->knob = NetworkKnobKind::Choice;
        const double defaultValue = value.toDouble();
        for (const QJsonValue& item : choices) {
            const QJsonObject option = item.toObject();
            NetworkChoice choice;
            choice.id = toStd(option.value(QLatin1String("name")));
            choice.label = shaderChoiceLabel(choice.id);
            const double optionValue = option.value(QLatin1String("value")).toDouble();
            choice.value = formatNumber(optionValue);
            if (optionValue == defaultValue) {
                attribute->defaultChoice = (int)attribute->choices.size();
            }
            attribute->choices.push_back(choice);
        }
    } else if (type == "Int") {
        setDimensions(attribute, NetworkKnobKind::Int, 1, value);
    } else if (type == "Bool") {
        setDimensions(attribute, NetworkKnobKind::Bool, 1, value);
    } else if (type == "Rgb") {
        setDimensions(attribute, NetworkKnobKind::Color, 3, value, rgb());
    } else if (type == "Vec2f") {
        setDimensions(attribute, NetworkKnobKind::Double, 2, value, { "x", "y" });
    } else if ((type == "Vec3f") || (type == "Vec3d")) {
        setDimensions(attribute, NetworkKnobKind::Double, 3, value, xyz());
    } else if (type == "Mat4d") {
        setDimensions(attribute, NetworkKnobKind::Double, 16, value);
    } else if (type == "String") {
        attribute->knob = json.contains(QLatin1String("asset")) ? NetworkKnobKind::File : NetworkKnobKind::String;
        attribute->defaultText = toStd(value);
    } else if ((type == "SceneObject*") && ((toStd(json.value(QLatin1String("interface"))) == "Node") || (toStd(json.value(QLatin1String("interface"))) == "Camera"))) {
        // A shader space is named, not wired: the name of a coordinate system bound to the
        // geometry, whose prim (a camera for a projection) gives the space.
        attribute->knob = NetworkKnobKind::String;
        attribute->linkable = false;
        attribute->portOnly = false;
    } else if ((type == "SceneObject*") || (type == "SceneObjectVector")) {
        attribute->knob = NetworkKnobKind::None;
    } else if ((type == "FloatVector") || (type == "IntVector") || (type == "RgbVector")) {
        attribute->knob = NetworkKnobKind::Table;
        attribute->defaultText = tableText(value);
    } else {
        *error = "attribute " + attribute->name + " has the unknown type " + type;

        return false;
    }
    if (json.contains(QLatin1String("min"))) {
        attribute->hasDisplayMinimum = true;
        attribute->displayMinimum = json.value(QLatin1String("min")).toDouble();
    }
    if (json.contains(QLatin1String("max"))) {
        attribute->hasDisplayMaximum = true;
        attribute->displayMaximum = json.value(QLatin1String("max")).toDouble();
    }
    const std::string interface = toStd(json.value(QLatin1String("interface")));
    attribute->port.type = interface.empty() ? type : interface;
    attribute->port.typeClass = typeClassOf(moonRayTypeTable(), attribute->port.type);
    attribute->hint = toStd(json.value(QLatin1String("comment")));
    if (attribute->knob == NetworkKnobKind::String && (type == "SceneObject*")) {
        attribute->hint += std::string(attribute->hint.empty() ? "" : "\n\n") + kCoordinateSystemHint;
    }
    attribute->group = toStd(json.value(QLatin1String("subgroup")));

    return true;
}

bool
mapPreviewAttribute(const QJsonObject& json,
                    NetworkAttribute* attribute,
                    std::string* error)
{
    const std::string type = toStd(json.value(QLatin1String("type")));
    const QJsonValue value = json.value(QLatin1String("default"));
    const QJsonArray choices = json.value(QLatin1String("enum")).toArray();

    if ((type == "token") && !choices.isEmpty()) {
        attribute->knob = NetworkKnobKind::Choice;
        const std::string defaultName = toStd(value);
        for (const QJsonValue& item : choices) {
            const QJsonObject option = item.toObject();
            NetworkChoice choice;
            choice.id = toStd(option.value(QLatin1String("name")));
            choice.label = shaderChoiceLabel(choice.id);
            choice.value = choice.id;
            if (choice.id == defaultName) {
                attribute->defaultChoice = (int)attribute->choices.size();
            }
            attribute->choices.push_back(choice);
        }
    } else if (type == "float") {
        setDimensions(attribute, NetworkKnobKind::Double, 1, value);
    } else if (type == "int") {
        setDimensions(attribute, NetworkKnobKind::Int, 1, value);
    } else if (type == "float2") {
        setDimensions(attribute, NetworkKnobKind::Double, 2, value, { "x", "y" });
    } else if ((type == "float3") || (type == "vector3f") || (type == "normal3f") || (type == "point3f")) {
        setDimensions(attribute, NetworkKnobKind::Double, 3, value, xyz());
    } else if (type == "float4") {
        setDimensions(attribute, NetworkKnobKind::Double, 4, value, { "r", "g", "b", "a" });
    } else if (type == "color3f") {
        setDimensions(attribute, NetworkKnobKind::Color, 3, value, rgb());
    } else if ((type == "string") || (type == "token")) {
        attribute->knob = NetworkKnobKind::String;
        attribute->defaultText = toStd(value);
    } else if (type == "asset") {
        attribute->knob = NetworkKnobKind::File;
        attribute->defaultText = toStd(value);
    } else {
        *error = "attribute " + attribute->name + " has the unknown type " + type;

        return false;
    }
    attribute->port.type = type;
    attribute->port.typeClass = typeClassOf(previewTypeTable(), type);
    attribute->hint = "Type: " + type;
    const std::string defaultText = defaultDescription(value);
    if (!defaultText.empty()) {
        attribute->hint += "\nDefault: " + defaultText;
    }

    return true;
}

// A kernel attribute's type is its type under the node's first signature; the signatures retype
// its port, never its knob.
bool
mapKernelAttribute(const QJsonObject& json,
                   NetworkAttribute* attribute,
                   std::string* error)
{
    const std::string type = toStd(json.value(QLatin1String("type")));
    const QJsonValue value = json.value(QLatin1String("default"));
    const QJsonArray choices = json.value(QLatin1String("enum")).toArray();

    if (!kernelPortTypeTable().count(type)) {
        *error = "attribute " + attribute->name + " has the unknown type " + type;

        return false;
    }
    // An option is an id, or an object with an id, a label and a hint; the hints are listed in the
    // attribute's hint.
    std::string optionHints;
    if (!choices.isEmpty()) {
        attribute->knob = NetworkKnobKind::Choice;
        const std::string defaultName = toStd(value);
        for (const QJsonValue& item : choices) {
            NetworkChoice choice;
            if (item.isObject()) {
                const QJsonObject option = item.toObject();
                choice.id = toStd(option.value(QLatin1String("id")));
                choice.label = toStd(option.value(QLatin1String("label")));
                const std::string optionHint = toStd(option.value(QLatin1String("hint")));
                if (!optionHint.empty()) {
                    optionHints += "\n" + (choice.label.empty() ? choice.id : choice.label) + ": " + optionHint;
                }
            } else {
                choice.id = toStd(item);
            }
            if (choice.id.empty()) {
                *error = "attribute " + attribute->name + " has an option without an id";

                return false;
            }
            if (choice.label.empty()) {
                choice.label = shaderChoiceLabel(choice.id);
            }
            choice.value = choice.id;
            if (choice.id == defaultName) {
                attribute->defaultChoice = (int)attribute->choices.size();
            }
            attribute->choices.push_back(choice);
        }
    } else if (type == "float") {
        setDimensions(attribute, NetworkKnobKind::Double, 1, value);
    } else if (type == "int") {
        setDimensions(attribute, NetworkKnobKind::Int, 1, value);
    } else if (type == "vector") {
        setDimensions(attribute, NetworkKnobKind::Double, 3, value, xyz());
    } else if (type == "vector2") {
        setDimensions(attribute, NetworkKnobKind::Double, 2, value, { "x", "y" });
    } else if (type == "vector4") {
        setDimensions(attribute, NetworkKnobKind::Double, 4, value, { "x", "y", "z", "w" });
    } else if (type == "string") {
        attribute->knob = NetworkKnobKind::String;
        attribute->defaultText = toStd(value);
    } else if (!attribute->portOnly) {
        *error = "attribute " + attribute->name + " of type " + type + " has no knob, so it must be port_only";

        return false;
    }
    if (json.contains(QLatin1String("min"))) {
        attribute->hasDisplayMinimum = true;
        attribute->displayMinimum = json.value(QLatin1String("min")).toDouble();
    }
    if (json.contains(QLatin1String("max"))) {
        attribute->hasDisplayMaximum = true;
        attribute->displayMaximum = json.value(QLatin1String("max")).toDouble();
    }
    attribute->port.type = type;
    attribute->port.typeClass = typeClassOf(kernelPortTypeTable(), type);
    attribute->hint = toStd(json.value(QLatin1String("hint")));
    if (!optionHints.empty()) {
        attribute->hint += (attribute->hint.empty() ? optionHints.substr(1) : optionHints);
    }

    return true;
}

// Gives every attribute of each ramp the ramp's knob: its label, and curves with one control point
// per position, from the ramp's positions, values and interpolations arrays.
void
rampCurves(const QJsonArray& attributes,
           NetworkNodeLayout* layout)
{
    struct Ramp {
        std::vector<double> positions;
        std::vector<std::vector<double>> values;
        std::vector<double> interpolations;
        std::string hint;
    };
    std::map<std::string, Ramp> ramps;

    for (const QJsonValue& item : attributes) {
        const QJsonObject json = item.toObject();
        const QJsonObject structure = json.value(QLatin1String("structure")).toObject();
        const std::string name = toStd(structure.value(QLatin1String("name")));
        if (name.empty()) {
            continue;
        }
        Ramp& ramp = ramps[name];
        const std::string path = toStd(structure.value(QLatin1String("path")));
        const QJsonValue value = json.value(QLatin1String("default"));
        if (path == "positions") {
            ramp.positions = numbers(value);
        } else if (path == "values") {
            for (const QJsonValue& row : value.toArray()) {
                ramp.values.push_back(numbers(row));
            }
            ramp.hint = toStd(json.value(QLatin1String("comment")));
        } else if (path == "interpolation_types") {
            ramp.interpolations = numbers(value);
        }
    }
    for (NetworkAttribute& attribute : layout->attributes) {
        const std::map<std::string, Ramp>::const_iterator it = ramps.find(attribute.ramp);
        if (attribute.ramp.empty() || (it == ramps.end())) {
            continue;
        }
        const Ramp& ramp = it->second;
        attribute.label = shaderLabelFromScriptName(attribute.ramp);
        if (!ramp.hint.empty()) {
            attribute.hint = ramp.hint;
        }
        attribute.curves.assign(attribute.dimensions, std::vector<NetworkCurvePoint>());
        for (std::size_t i = 0; i < ramp.positions.size(); ++i) {
            const std::vector<double> none;
            const std::vector<double>& values = (i < ramp.values.size()) ? ramp.values[i] : none;
            for (int d = 0; d < attribute.dimensions; ++d) {
                NetworkCurvePoint point;
                point.x = ramp.positions[i];
                point.y = (d < (int)values.size()) ? values[d] : 0.;
                point.interpolation = rampInterpolation((i < ramp.interpolations.size()) ? (int)ramp.interpolations[i] : 1);
                attribute.curves[d].push_back(point);
            }
        }
    }
}

// What registering a node's plug-in reads: its plug-in ID, label, grouping, category and targets.
void
setIdentity(const std::string& renderer,
            const QJsonObject& node,
            NetworkNodeLayout* layout)
{
    const std::string id = toStd(node.value(QLatin1String("id")));
    const std::string pluginId = toStd(node.value(QLatin1String("plugin_id")));

    layout->pluginId = pluginId.empty() ? id : pluginId;
    layout->shaderId = pluginId.empty() ? std::string() : id;
    layout->label = shaderLabelFromScriptName(toStd(node.value(QLatin1String("name"))));
    layout->category = shaderLabelFromScriptName(toStd(node.value(QLatin1String("kind"))));
    if (renderer == kRendererKernel) {
        layout->grouping = std::string(kKernelNodeGroup) + "/" + layout->category;
    } else {
        layout->grouping = (renderer == kRendererCycles) ? kShaderGroupCycles : (renderer == kRendererPreview) ? kShaderGroupPreview
                                                                                                               : kShaderGroupMoonRay;
    }
    layout->targets.clear();
    for (const QJsonValue& target : node.value(QLatin1String("targets")).toArray()) {
        layout->targets.push_back(toStd(target));
    }
}

NetworkAttribute*
findLayoutAttribute(NetworkNodeLayout* layout,
                    const std::string& name)
{
    for (NetworkAttribute& attribute : layout->attributes) {
        if (attribute.name == name) {
            return &attribute;
        }
    }

    return nullptr;
}

// The layout table's image file attributes: each becomes a port an image feeds, never shown by
// default, and keeps its knob for a file path.
bool
readImageInputs(const QJsonObject& imageInputs,
                NetworkNodeLayout* layout,
                std::string* error)
{
    for (QJsonObject::const_iterator it = imageInputs.constBegin(); it != imageInputs.constEnd(); ++it) {
        NetworkAttribute* attribute = findLayoutAttribute(layout, toStd(it.key()));
        if (!attribute) {
            *error = "the image input " + toStd(it.key()) + " is not an attribute";

            return false;
        }
        attribute->image = true;
        attribute->linkable = true;
        attribute->port.varying = false;
        const QJsonObject settings = it.value().toObject();
        for (QJsonObject::const_iterator setting = settings.constBegin(); setting != settings.constEnd(); ++setting) {
            if (!findLayoutAttribute(layout, toStd(setting.key()))) {
                *error = "the image input " + attribute->name + " sets " + toStd(setting.key()) + ", which is not an attribute";

                return false;
            }
            attribute->imageSettings.push_back(std::make_pair(toStd(setting.key()), toStd(setting.value())));
        }
    }

    return true;
}

bool
readVdbInputs(const QJsonObject& vdbInputs,
              NetworkNodeLayout* layout,
              std::string* error)
{
    for (QJsonObject::const_iterator it = vdbInputs.constBegin(); it != vdbInputs.constEnd(); ++it) {
        NetworkAttribute* attribute = findLayoutAttribute(layout, toStd(it.key()));
        if (!attribute) {
            *error = "the VDB input " + toStd(it.key()) + " is not an attribute";

            return false;
        }
        attribute->image = true;
        attribute->vdb = true;
        attribute->linkable = true;
        attribute->port.varying = false;
        attribute->vdbGrid = toStd(it.value().toObject().value(QLatin1String("grid")).toString());
        if (!findLayoutAttribute(layout, attribute->vdbGrid)) {
            *error = "the VDB input " + attribute->name + " names no grid attribute";

            return false;
        }
    }

    return true;
}

bool
buildLayout(const std::string& renderer,
            const QJsonObject& node,
            const QJsonObject& nodeLayout,
            NetworkNodeLayout* layout,
            std::string* error)
{
    const bool cycles = (renderer == kRendererCycles);
    const bool preview = (renderer == kRendererPreview);
    const bool kernel = (renderer == kRendererKernel);
    const std::string name = toStd(node.value(QLatin1String("name")));

    setIdentity(renderer, node, layout);
    layout->description = rendererLabel(renderer) + " " + toStd(node.value(QLatin1String("kind"))) + " " + name + ".";
    if (kernel && node.contains(QLatin1String("description"))) {
        layout->description = toStd(node.value(QLatin1String("description")));
    }

    // The page of each attribute a layout group lists, and the pages in their order.
    std::map<std::string, std::string> listedPage;
    std::vector<std::string> groupOrder;
    if (cycles) {
        for (const QJsonValue& item : nodeLayout.value(QLatin1String("groups")).toArray()) {
            const QJsonObject group = item.toObject();
            const std::string page = toStd(group.value(QLatin1String("name")));
            groupOrder.push_back(page);
            for (const QJsonValue& attribute : group.value(QLatin1String("attributes")).toArray()) {
                listedPage[toStd(attribute)] = page;
            }
        }
    } else {
        for (const QJsonValue& group : node.value(QLatin1String("groups")).toArray()) {
            groupOrder.push_back(toStd(group));
        }
    }
    const std::string fallbackPage = groupOrder.empty() ? kControlsPage : kOtherPage;

    // Cycles leaves some array defaults empty and fills them only where its node is made (an
    // empty colour ramp alpha is opaque); the layout table holds the values that match.
    const QJsonObject defaults = cycles ? nodeLayout.value(QLatin1String("defaults")).toObject() : QJsonObject();
    int defaultsUsed = 0;
    std::set<std::string> knobPages;
    for (const QJsonValue& item : node.value(QLatin1String("attributes")).toArray()) {
        QJsonObject json = item.toObject();
        if (defaults.contains(json.value(QLatin1String("name")).toString())) {
            json.insert(QLatin1String("default"), defaults.value(json.value(QLatin1String("name")).toString()));
            ++defaultsUsed;
        }
        NetworkAttribute attribute;
        attribute.name = toStd(json.value(QLatin1String("name")));
        attribute.label = shaderLabelFromScriptName(attribute.name);
        attribute.linkable = json.value(QLatin1String("linkable")).toBool();
        attribute.portOnly = json.value(QLatin1String("port_only")).toBool();
        if (cycles) {
            const std::map<std::string, std::string>::const_iterator it = listedPage.find(attribute.name);
            attribute.page = (it == listedPage.end()) ? fallbackPage : it->second;
        } else {
            attribute.page = toStd(json.value(QLatin1String("group")));
            if (attribute.page.empty()) {
                attribute.page = fallbackPage;
            } else if (std::find(groupOrder.begin(), groupOrder.end(), attribute.page) == groupOrder.end()) {
                groupOrder.push_back(attribute.page);
            }
        }
        bool mapped = false;
        if (cycles) {
            mapped = mapCyclesAttribute(json, &attribute, error);
        } else if (preview) {
            mapped = mapPreviewAttribute(json, &attribute, error);
        } else if (kernel) {
            mapped = mapKernelAttribute(json, &attribute, error);
        } else {
            mapped = mapMoonRayAttribute(json, &attribute, error);
        }
        if (!mapped) {
            *error = layout->pluginId + ": " + *error;

            return false;
        }
        attribute.port.attribute = attribute.name;
        attribute.port.page = attribute.page;
        attribute.port.array = json.value(QLatin1String("array")).toBool();
        // Every kernel port carries a per-element value, port-only ones included.
        attribute.port.varying = kernel ? attribute.linkable : (attribute.linkable && !attribute.portOnly);
        if (attribute.knob != NetworkKnobKind::None) {
            knobPages.insert(attribute.page);
        }
        layout->attributes.push_back(attribute);
    }
    if (defaultsUsed != defaults.size()) {
        *error = layout->pluginId + ": a layout default names an attribute the node does not have";

        return false;
    }
    if (renderer == kRendererMoonRay) {
        rampCurves(node.value(QLatin1String("attributes")).toArray(), layout);
    }
    if (!readImageInputs(nodeLayout.value(QLatin1String("image_inputs")).toObject(), layout, error)) {
        *error = layout->pluginId + ": " + *error;

        return false;
    }
    if (!readVdbInputs(nodeLayout.value(QLatin1String("vdb_inputs")).toObject(), layout, error)) {
        *error = layout->pluginId + ": " + *error;

        return false;
    }
    groupOrder.push_back(fallbackPage);
    for (const std::string& page : groupOrder) {
        if (knobPages.count(page) && (std::find(layout->pages.begin(), layout->pages.end(), page) == layout->pages.end())) {
            layout->pages.push_back(page);
        }
    }

    for (const QJsonValue& item : node.value(QLatin1String("outputs")).toArray()) {
        const QJsonObject json = item.toObject();
        OutputPortDescriptor output;
        output.name = toStd(json.value(QLatin1String("name")));
        const std::string interface = toStd(json.value(QLatin1String("interface")));
        output.type = interface.empty() ? toStd(json.value(QLatin1String("type"))) : interface;
        output.typeClass = typeClassOf(typeTableOf(renderer), output.type);
        output.array = json.value(QLatin1String("array")).toBool();
        layout->outputs.push_back(output);
    }

    for (const QJsonValue& alias : nodeLayout.value(QLatin1String("search_aliases")).toArray()) {
        layout->searchAliases.push_back(toStd(alias));
    }

    // An empty list is a node whose only default ports are its port-only attributes.
    if (!nodeLayout.contains(QLatin1String("key_ports"))) {
        for (const NetworkAttribute& attribute : layout->attributes) {
            if (attribute.linkable && !attribute.image) {
                layout->defaultPorts.push_back(attribute.name);
            }
        }
    } else {
        for (const QJsonValue& port : nodeLayout.value(QLatin1String("key_ports")).toArray()) {
            layout->defaultPorts.push_back(toStd(port));
        }
        for (const NetworkAttribute& attribute : layout->attributes) {
            if (attribute.portOnly) {
                layout->defaultPorts.push_back(attribute.name);
            }
        }
    }

    return true;
}

bool
readResource(const QString& path,
             QByteArray* data)
{
    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    *data = file.readAll();

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::string
shaderLabelFromScriptName(const std::string& scriptName)
{
    std::vector<std::string> words;
    std::string word;
    const std::size_t n = scriptName.size();

    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)scriptName[i];
        if ((c == '_') || (c == '.') || (c == ' ') || (c == '-')) {
            if (!word.empty()) {
                words.push_back(word);
                word.clear();
            }
            continue;
        }
        if (!word.empty()) {
            const unsigned char prev = (unsigned char)word.back();
            const bool next = (i + 1 < n) && std::islower((unsigned char)scriptName[i + 1]);
            const bool lowerToUpper = std::islower(prev) && std::isupper(c);
            // The last capital of a run starts the next word: "IORLevel" is "IOR Level".
            const bool runEnds = std::isupper(prev) && std::isupper(c) && next;
            // A dimension suffix stays whole: "texture3d" is "Texture 3D", "combine2" is "Combine 2".
            const bool dimensionD = ((c == 'd') || (c == 'D')) && std::isdigit(prev) && ((i + 1 == n) || !std::isalnum((unsigned char)scriptName[i + 1]) || std::isupper((unsigned char)scriptName[i + 1]));
            const bool digitChange = !dimensionD && ((std::isdigit(prev) != 0) != (std::isdigit(c) != 0));
            if (lowerToUpper || runEnds || digitChange) {
                words.push_back(word);
                word.clear();
            }
        }
        word += (char)c;
    }
    if (!word.empty()) {
        words.push_back(word);
    }

    std::string ret;
    for (const std::string& w : words) {
        std::string lower = w;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        const std::map<std::string, std::string>::const_iterator acronym = acronyms().find(lower);
        std::string out = (acronym == acronyms().end()) ? w : acronym->second;
        if (acronym == acronyms().end()) {
            out[0] = (char)std::toupper((unsigned char)out[0]);
            if (std::isdigit((unsigned char)out[0])) {
                out.back() = (char)std::toupper((unsigned char)out.back());
            }
        }
        if (!ret.empty()) {
            ret += ' ';
        }
        ret += out;
    }

    return ret;
}

std::string
shaderChoiceLabel(const std::string& name)
{
    for (const char c : name) {
        if (!std::isalnum((unsigned char)c) && (c != '_') && (c != ' ')) {
            return name;
        }
    }
    std::vector<std::string> words;
    std::string word;
    for (std::size_t i = 0; i <= name.size(); ++i) {
        const char c = (i < name.size()) ? name[i] : ' ';
        if ((c == '_') || (c == ' ')) {
            if (!word.empty()) {
                words.push_back(word);
                word.clear();
            }
            continue;
        }
        // A capital splits only a word of two lower case letters or more: sRGB and fBM stay whole.
        const std::size_t n = word.size();
        if ((n >= 2) && std::isupper((unsigned char)c) && std::islower((unsigned char)word[0]) && std::islower((unsigned char)word[n - 1]) && std::islower((unsigned char)word[n - 2])) {
            words.push_back(word);
            word.clear();
        }
        word += c;
    }

    std::string ret;
    for (const std::string& w : words) {
        std::string lower = w;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        const std::map<std::string, std::string>::const_iterator acronym = acronyms().find(lower);
        std::string out = w;
        if (acronym != acronyms().end()) {
            out = acronym->second;
        } else if (lower == w) {
            out[0] = (char)std::toupper((unsigned char)out[0]);
        }
        if (!ret.empty()) {
            ret += ' ';
        }
        ret += out;
    }

    return ret;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// A manifest is read into its renderer, its nodes and the nodes' layout entries keyed by ID.
struct ManifestDocument {
    std::string renderer;
    QJsonArray nodes;
    QJsonObject nodeLayouts;
};

bool
readManifest(const QByteArray& manifest,
             const QByteArray& layout,
             ManifestDocument* document,
             std::string* error)
{
    // Qt's number parser raises overflow on the cycles manifest's 3.4028235e+38 limits, and debug
    // builds trap that on the calling thread.
    const boost_adaptbx::floating_point::FpTrapGuard noTraps;
    QJsonParseError parseError;
    const QJsonDocument manifestDocument = QJsonDocument::fromJson(manifest, &parseError);

    if (!manifestDocument.isObject()) {
        *error = "the manifest is not a JSON object: " + toStd(parseError.errorString());

        return false;
    }
    const QJsonDocument layoutDocument = QJsonDocument::fromJson(layout, &parseError);
    if (!layoutDocument.isObject()) {
        *error = "the layout is not a JSON object: " + toStd(parseError.errorString());

        return false;
    }
    const QJsonObject root = manifestDocument.object();
    document->renderer = toStd(root.value(QLatin1String("renderer")));
    if ((document->renderer != kRendererCycles) && (document->renderer != kRendererMoonRay) && (document->renderer != kRendererPreview)
        && (document->renderer != kRendererKernel)) {
        *error = "the manifest's renderer \"" + document->renderer + "\" is not one this build reads";

        return false;
    }
    document->nodes = root.value(QLatin1String("nodes")).toArray();
    document->nodeLayouts = layoutDocument.object().value(QLatin1String("nodes")).toObject();

    return true;
}

QJsonObject
nodeLayoutOf(const ManifestDocument& document,
             const QJsonObject& node)
{
    return document.nodeLayouts.value(node.value(QLatin1String("id")).toString()).toObject();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
parseShaderManifest(const QByteArray& manifest,
                    const QByteArray& layout,
                    std::vector<NetworkNodeLayout>* layouts,
                    std::string* error)
{
    ManifestDocument document;

    if (!readManifest(manifest, layout, &document, error)) {
        return false;
    }
    for (const QJsonValue& item : document.nodes) {
        const QJsonObject node = item.toObject();
        NetworkNodeLayout built;
        if (!buildLayout(document.renderer, node, nodeLayoutOf(document, node), &built, error)) {
            return false;
        }
        layouts->push_back(built);
    }

    return true;
}

const std::map<std::string, PortTypeClass>&
shaderTargetPortTypeTable(const std::string& target)
{
    static const std::map<std::string, PortTypeClass> none;

    if (target == kShaderTargetCycles) {
        return cyclesTypeTable();
    }
    if (target == kShaderTargetMoonRay) {
        return moonRayTypeTable();
    }
    if (target == kShaderTargetPreview) {
        return previewTypeTable();
    }
    if (target == kShaderTargetMaterialX) {
        return mtlxPortTypeTable();
    }

    return none;
}

void
registerShaderPortTypeTables()
{
    registerPortTypeTable(kRendererCycles, cyclesTypeTable());
    registerPortTypeTable(kRendererMoonRay, moonRayTypeTable());
    registerPortTypeTable(kRendererPreview, previewTypeTable());

    PortColor cycles;
    cycles.r = 232;
    cycles.g = 125;
    cycles.b = 13;
    registerNetworkTargetColor(kRendererCycles, cycles);
    PortColor moonRay;
    moonRay.r = 64;
    moonRay.g = 140;
    moonRay.b = 224;
    registerNetworkTargetColor(kRendererMoonRay, moonRay);
    registerNetworkTargetLabel(kRendererCycles, "Cycles");
    registerNetworkTargetLabel(kRendererMoonRay, "MoonRay");
    PortColor preview;
    preview.r = 96;
    preview.g = 176;
    preview.b = 96;
    registerNetworkTargetColor(kRendererPreview, preview);
    registerNetworkTargetLabel(kRendererPreview, rendererLabel(kRendererPreview));
    // No conversions for MaterialX: its nodes connect equal types only.
    registerPortTypeTable(kShaderTargetMaterialX, mtlxPortTypeTable());
    PortColor materialX;
    materialX.r = 168;
    materialX.g = 104;
    materialX.b = 216;
    registerNetworkTargetColor(kShaderTargetMaterialX, materialX);
    registerNetworkTargetLabel(kShaderTargetMaterialX, "MaterialX");

    PortConversions conversions;
    conversions.classes = numericPortConversions();
    conversions.textureFeedsVarying = true;
    registerPortConversions(kRendererCycles, conversions);
    registerPortConversions(kRendererPreview, conversions);
    // A shader Parameter's string output is "string" for every renderer; MoonRay spells it "String".
    // The preview's asset is a string too, but a Parameter's string is no asset path.
    PortConversions moonRayConversions = conversions;
    moonRayConversions.classes.emplace_back(PortTypeClass::String, PortTypeClass::String);
    registerPortConversions(kRendererMoonRay, moonRayConversions);
}

std::size_t
registerBuiltinShaderPlugins()
{
    static std::size_t registered = 0;
    static bool done = false;

    if (done) {
        return registered;
    }
    done = true;
    registerShaderPortTypeTables();
    static const char* const renderers[] = { kRendererCycles, kRendererMoonRay, kRendererPreview };
    for (const char* renderer : renderers) {
        const QString base = QString::fromUtf8(":/Shaders/") + QString::fromUtf8(renderer);
        QByteArray manifest;
        QByteArray layout;
        if (!readResource(base + QString::fromUtf8(".json"), &manifest) || !readResource(base + QString::fromUtf8("_layout.json"), &layout)) {
            qWarning() << "The shader manifest of" << renderer << "is missing from the build.";
            continue;
        }
        ManifestDocument document;
        std::string error;
        if (!readManifest(manifest, layout, &document, &error)) {
            qWarning() << "The shader manifest of" << renderer << "cannot be read:" << QString::fromUtf8(error.c_str());
            continue;
        }
        // Registering needs a node's identity only; its attributes are mapped when the first node
        // of it is built, so that startup reads the manifests and maps nothing.
        for (const QJsonValue& item : document.nodes) {
            const QJsonObject node = item.toObject();
            const QJsonObject nodeLayout = nodeLayoutOf(document, node);
            const std::string rendererName = document.renderer;
            NetworkNodeLayout identity;
            setIdentity(rendererName, node, &identity);
            NetworkNode::addLayoutBuilder(identity.pluginId, [rendererName, node, nodeLayout](NetworkNodeLayout* built, std::string* buildError) {
                return buildLayout(rendererName, node, nodeLayout, built, buildError);
            });
            if (NetworkNode::registerPlugin(identity)) {
                ++registered;
            }
        }
    }
    registered += registerMtlxShaderPlugins(MtlxLibrary::standard());

    return registered;
}

NATRON_NAMESPACE_EXIT
