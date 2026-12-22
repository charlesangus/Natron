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

#include "GeoAttribPaint.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cstddef>
#include <exception>
#include <set>
#include <span>
#include <utility>

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QMetaObject>
#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintBrush.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintInteract.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kLruSize = 8;
constexpr std::size_t kAbortStride = 65536;
const char* const kStrokeCountAttribute = "__strokeCount";

bool
isIdentifier(const std::string& name)
{
    if (name.empty() || !(std::isalpha((unsigned char)name[0]) || (name[0] == '_'))) {
        return false;
    }
    for (char c : name) {
        if (!(std::isalnum((unsigned char)c) || (c == '_'))) {
            return false;
        }
    }

    return true;
}

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isspace((unsigned char)c) != 0; });
}

int
tupleSizeOf(GeoPaintAttribTypeEnum type)
{
    return (type == eGeoPaintAttribColor) ? 3 : 1;
}

std::string
storageName(GeoStorageEnum storage)
{
    switch (storage) {
    case eGeoStorageInt32:
        return "int32";
    case eGeoStorageInt64:
        return "int64";
    case eGeoStorageFloat32:
        return "float32";
    case eGeoStorageFloat64:
        return "float64";
    case eGeoStorageString:
        return "string";
    }

    return "unknown";
}

std::string
describeAttribute(const GeoAttribute& attribute)
{
    return storageName(attribute.storage()) + "[" + std::to_string(attribute.tupleSize()) + "]" + (attribute.isArray() ? " array" : "");
}

std::string
describeType(GeoPaintAttribTypeEnum type)
{
    switch (type) {
    case eGeoPaintAttribColor:
        return "color (float32[3])";
    case eGeoPaintAttribFloat:
        return "float (float32[1])";
    case eGeoPaintAttribInteger:
        return "integer (int32[1])";
    }

    return "unknown";
}

// Either precision of the type's kind is accepted, and kept on output.
bool
attributeMatches(const GeoAttribute& attribute,
                 GeoPaintAttribTypeEnum type)
{
    if (attribute.isArray() || (attribute.tupleSize() != tupleSizeOf(type))) {
        return false;
    }
    if (type == eGeoPaintAttribInteger) {
        return (attribute.storage() == eGeoStorageInt32) || (attribute.storage() == eGeoStorageInt64);
    }

    return (attribute.storage() == eGeoStorageFloat32) || (attribute.storage() == eGeoStorageFloat64);
}

GeoAttributeDesc
descOf(const GeoAttribPaintAttribute& attribute)
{
    GeoAttributeDesc desc;
    desc.name = attribute.name;
    desc.storage = (attribute.type == eGeoPaintAttribInteger) ? eGeoStorageInt32 : eGeoStorageFloat32;
    desc.tupleSize = tupleSizeOf(attribute.type);
    desc.typeInfo = (attribute.type == eGeoPaintAttribColor) ? eGeoTypeInfoColour : eGeoTypeInfoNone;

    return desc;
}

float
readFloat(const GeoAttribute& attribute,
          std::size_t offset,
          int component)
{
    switch (attribute.storage()) {
    case eGeoStorageFloat32:
        return attribute.get<float>(offset, component);
    case eGeoStorageFloat64:
        return (float)attribute.get<double>(offset, component);
    case eGeoStorageInt32:
        return (float)attribute.get<std::int32_t>(offset, component);
    case eGeoStorageInt64:
        return (float)attribute.get<std::int64_t>(offset, component);
    case eGeoStorageString:
        break;
    }

    return 0.f;
}

std::int32_t
readInt(const GeoAttribute& attribute,
        std::size_t offset)
{
    switch (attribute.storage()) {
    case eGeoStorageInt32:
        return attribute.get<std::int32_t>(offset);
    case eGeoStorageInt64:
        return (std::int32_t)attribute.get<std::int64_t>(offset);
    case eGeoStorageFloat32:
        return (std::int32_t)attribute.get<float>(offset);
    case eGeoStorageFloat64:
        return (std::int32_t)attribute.get<double>(offset);
    case eGeoStorageString:
        break;
    }

    return 0;
}

void
writeFloat(GeoAttribute& attribute,
           std::size_t offset,
           int component,
           float value)
{
    if (attribute.storage() == eGeoStorageFloat64) {
        attribute.set<double>(offset, (double)value, component);
    } else {
        attribute.set<float>(offset, value, component);
    }
}

void
writeInt(GeoAttribute& attribute,
         std::size_t offset,
         std::int32_t value)
{
    if (attribute.storage() == eGeoStorageInt64) {
        attribute.set<std::int64_t>(offset, (std::int64_t)value);
    } else {
        attribute.set<std::int32_t>(offset, value);
    }
}

// The values the paint of one attribute composites over, per point number.
struct InputValues {
    std::vector<float> values;
    std::vector<std::int32_t> ints;

    GeoPaintInput view() const
    {
        GeoPaintInput input;
        input.values = std::span<const float>(values.data(), values.size());
        input.ints = std::span<const std::int32_t>(ints.data(), ints.size());

        return input;
    }
};

InputValues
readInputValues(const GeoDetail& detail,
                const std::vector<std::size_t>& offsets,
                const GeoAttribPaintAttribute& attribute)
{
    InputValues out;
    const std::size_t n = offsets.size();
    const GeoAttribute* source = detail.findAttribute(eGeoAttribClassPoint, attribute.name);
    if (source && !attributeMatches(*source, attribute.type)) {
        source = nullptr;
    }
    if (attribute.type == eGeoPaintAttribInteger) {
        out.ints.assign(n, 0);
        if (source) {
            for (std::size_t p = 0; p < n; ++p) {
                out.ints[p] = readInt(*source, offsets[p]);
            }
        }

        return out;
    }
    const int tuple = tupleSizeOf(attribute.type);
    out.values.assign(n * (std::size_t)tuple, (attribute.type == eGeoPaintAttribColor) ? 1.f : 0.f);
    if (source) {
        for (std::size_t p = 0; p < n; ++p) {
            for (int c = 0; c < tuple; ++c) {
                out.values[p * tuple + c] = readFloat(*source, offsets[p], c);
            }
        }
    }

    return out;
}

const GeoAttribPaintAttribute*
findListed(const std::vector<GeoAttribPaintAttribute>& attributes,
           const std::string& name)
{
    for (const GeoAttribPaintAttribute& a : attributes) {
        if (a.name == name) {
            return &a;
        }
    }

    return nullptr;
}

// Every field but the samples.
bool
sameSettings(const GeoPaintStroke& a,
             const GeoPaintStroke& b)
{
    return (a.operation == b.operation) && (a.attribute == b.attribute) && (a.attribType == b.attribType) && (a.value == b.value)
        && (a.intValue == b.intValue) && (a.mode == b.mode) && (a.shape == b.shape) && (a.radius == b.radius)
        && (a.spraySize == b.spraySize) && (a.opacity == b.opacity) && (a.softEdge == b.softEdge)
        && (a.connectedOnly == b.connectedOnly) && (a.frontFaceOnly == b.frontFaceOnly) && (a.visibleOnly == b.visibleOnly)
        && (a.visibilityBias == b.visibilityBias) && (a.opacityPressure == b.opacityPressure)
        && (a.radiusPressure == b.radiusPressure) && (a.group == b.group) && (a.mirror == b.mirror)
        && (a.mirrorOrigin == b.mirrorOrigin) && (a.mirrorDirection == b.mirrorDirection);
}

// The points a stroke's group selects, per point storage offset; empty for every point.
GeoElementMask
paintableMask(const GeoDetail& detail,
              const std::string& group)
{
    GeoElementMask mask;
    if (isBlank(group)) {
        return mask;
    }
    std::string error;
    if (!geoSelectGroupAs(detail, group, eGeoSelectionClassPoints, &mask, &error)) {
        // A pattern that no longer parses paints nothing rather than everything.
        mask.assign((std::size_t)detail.pointMap().offsetSize(), 0);
    }

    return mask;
}

const char*
methodLabel(GeoPaintRecacheEnum method)
{
    switch (method) {
    case eGeoPaintRecacheOriginalValues:
        return "Original Values";
    case eGeoPaintRecacheReSendRays:
        return "Re-Send Rays";
    case eGeoPaintRecachePrimitiveUV:
        return "Primitive UV";
    case eGeoPaintRecacheTextureUV:
        return "Texture UV";
    }

    return "";
}

U64
mix64(U64 x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;

    return x ^ (x >> 31);
}

// A stable, well-separated colour for an integer value.
std::array<float, 3>
integerColour(std::int64_t value)
{
    const U64 h = mix64((U64)value);
    std::array<float, 3> c;
    for (int k = 0; k < 3; ++k) {
        c[k] = 0.15f + 0.85f * (float)((h >> (k * 16)) & 0xFFFF) / 65535.f;
    }

    return c;
}

} // namespace

GeoAttribPaint::GeoAttribPaint(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoAttribPaint::~GeoAttribPaint()
{
}

const NodeSpec*
GeoAttribPaint::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

const char*
GeoAttribPaint::attribTypeId(GeoPaintAttribTypeEnum type)
{
    switch (type) {
    case eGeoPaintAttribColor:
        return "color";
    case eGeoPaintAttribFloat:
        return "float";
    case eGeoPaintAttribInteger:
        return "integer";
    }

    return "";
}

void
GeoAttribPaint::initializeKnobs()
{
    KnobPagePtr page;
    // Knobs that only shape the strokes painted next: recorded strokes carry their values, so
    // changing them changes no output.
    auto brushOnly = [](const KnobIPtr& knob) {
        knob->setHashExempt(true);
        knob->setEvaluateOnChange(false);
    };
    auto finish = [&page](const KnobIPtr& knob,
                          const char* name,
                          const QString& toolTip) {
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setAnimationEnabled(false);
        page->addKnob(knob);
    };
    auto createBool = [this, &finish](const QString& label,
                                      const char* name,
                                      const QString& toolTip,
                                      bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setDefaultValue(defaultValue);
        finish(knob, name, toolTip);

        return knob;
    };
    auto createDouble = [this, &finish](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        double defaultValue,
                                        double minimum,
                                        double maximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(minimum);
        knob->setMaximum(maximum);
        finish(knob, name, toolTip);

        return knob;
    };
    auto createVector = [this, &finish](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::array<double, 3>& defaultValue) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString(), 3);
        for (int i = 0; i < 3; ++i) {
            knob->setDefaultValue(defaultValue[i], i);
        }
        finish(knob, name, toolTip);

        return knob;
    };
    auto createColor = [this, &finish](const QString& label,
                                       const char* name,
                                       const QString& toolTip,
                                       const std::array<double, 3>& defaultValue) {
        KnobColorPtr knob = createKnob<KnobColor>(label.toStdString(), 3);
        for (int i = 0; i < 3; ++i) {
            knob->setDefaultValue(defaultValue[i], i);
        }
        finish(knob, name, toolTip);

        return knob;
    };
    auto createInt = [this, &finish](const QString& label,
                                     const char* name,
                                     const QString& toolTip,
                                     int defaultValue) {
        KnobIntPtr knob = createKnob<KnobInt>(label.toStdString());
        knob->setDefaultValue(defaultValue);
        finish(knob, name, toolTip);

        return knob;
    };
    auto createChoice = [this, &finish](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::vector<ChoiceOption>& options,
                                        int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        finish(knob, name, toolTip);

        return knob;
    };
    auto createButton = [this, &page](const QString& label,
                                      const char* name,
                                      const QString& toolTip) {
        KnobButtonPtr knob = createKnob<KnobButton>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        page->addKnob(knob);

        return knob;
    };
    auto createHidden = [this, &finish](const QString& label,
                                        const char* name,
                                        const QString& toolTip) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setSecret(true);
        finish(knob, name, toolTip);

        return knob;
    };

    page = createKnob<KnobPage>(tr("Main").toStdString());
    _group.declare(this, page, kGeoAttribPaintParamGroup, nullptr, { { eGeoSelectionClassPoints }, eGeoSelectionClassPoints },
                   tr("The points new strokes may paint. Each stroke keeps the pattern it was painted with."));
    {
        KnobBoolPtr knob = createBool(tr("Display Group"), kGeoAttribPaintParamDisplayGroup,
                                      tr("While painting, shows the points Group leaves out in red."), false);
        brushOnly(knob);
        _displayGroup = knob;
    }
    {
        KnobBoolPtr knob = createBool(tr("Paint On Displayed Node"), kGeoAttribPaintParamPaintOnDisplayedNode,
                                      tr("Hit-tests the brush on the geometry the viewer shows instead of this node's "
                                         "input, so a deformed version downstream can be painted. Its point count must "
                                         "match the input's."),
                                      false);
        brushOnly(knob);
        _paintOnDisplayedNode = knob;
    }
    {
        KnobChoicePtr knob = createChoice(tr("Attribute"), kGeoAttribPaintParamAttribute,
                                          tr("The attribute new strokes paint, one of the Attributes table's rows."),
                                          { ChoiceOption("Cd", "Cd", std::string()) }, 0);
        brushOnly(knob);
        _attribute = knob;
    }
    _resetAllChanges = createButton(tr("Reset All Changes"), kGeoAttribPaintParamResetAllChanges,
                                    tr("Removes every stroke and the point cache, so the input passes through with the "
                                       "listed attributes at their defaults."));

    page = createKnob<KnobPage>(tr("Brush").toStdString());
    const std::vector<ChoiceOption> operations = {
        ChoiceOption("paintFG", tr("Paint FG").toStdString(), tr("Paints the foreground value.").toStdString()),
        ChoiceOption("smooth", tr("Smooth").toStdString(), tr("Blends each point toward the mean of its neighbours.").toStdString()),
        ChoiceOption("erase", tr("Erase").toStdString(), tr("Fades the paint back to the input's value.").toStdString()),
        ChoiceOption("sampleFG", tr("Sample FG").toStdString(), tr("Sets the foreground value to the value under the brush.").toStdString()),
        ChoiceOption("paintBG", tr("Paint BG").toStdString(), tr("Paints the background value.").toStdString()),
        ChoiceOption("sampleBG", tr("Sample BG").toStdString(), tr("Sets the background value to the value under the brush.").toStdString()),
    };
    const struct {
        QString label;
        const char* name;
        QString toolTip;
        GeoPaintOperationEnum defaultValue;
    } operationKnobs[] = {
        { tr("Left Button Operation"), kGeoAttribPaintParamLeftButtonOperation, tr("What dragging with the left button does."), eGeoPaintOperationPaintFG },
        { tr("Shift Left Button Operation"), kGeoAttribPaintParamShiftLeftButtonOperation, tr("What dragging with Shift and the left button does."), eGeoPaintOperationSmooth },
        { tr("Ctrl Left Button Operation"), kGeoAttribPaintParamCtrlLeftButtonOperation, tr("What dragging with Ctrl and the left button does."), eGeoPaintOperationErase },
        { tr("Middle Button Operation"), kGeoAttribPaintParamMiddleButtonOperation, tr("What dragging with the middle button does."), eGeoPaintOperationPaintBG },
        { tr("Shift Middle Button Operation"), kGeoAttribPaintParamShiftMiddleButtonOperation, tr("What dragging with Shift and the middle button does."), eGeoPaintOperationSmooth },
        { tr("Ctrl Middle Button Operation"), kGeoAttribPaintParamCtrlMiddleButtonOperation, tr("What dragging with Ctrl and the middle button does."), eGeoPaintOperationErase },
    };
    for (const auto& k : operationKnobs) {
        brushOnly(createChoice(k.label, k.name, k.toolTip, operations, (int)k.defaultValue));
    }
    brushOnly(createChoice(tr("Paint Mode"), kGeoAttribPaintParamPaintMode,
                           tr("How a paint stroke combines its value with the attribute: Over replaces it, Add adds "
                              "to it, Maximum and Minimum keep the larger or smaller, Multiply multiplies."),
                           { ChoiceOption("over", tr("Over").toStdString(), std::string()),
                             ChoiceOption("add", tr("Add").toStdString(), std::string()),
                             ChoiceOption("maximum", tr("Maximum").toStdString(), std::string()),
                             ChoiceOption("minimum", tr("Minimum").toStdString(), std::string()),
                             ChoiceOption("multiply", tr("Multiply").toStdString(), std::string()) },
                           (int)eGeoPaintModeOver));
    brushOnly(createChoice(tr("Shape"), kGeoAttribPaintParamShape,
                           tr("The points the brush reaches."),
                           { ChoiceOption("volume", tr("Volume").toStdString(),
                                          tr("Points within Radius of the hit, through the surface.").toStdString()),
                             ChoiceOption("surface", tr("Surface").toStdString(),
                                          tr("Points within Radius reached over the surface from the hit.").toStdString()),
                             ChoiceOption("screen", tr("Screen").toStdString(),
                                          tr("Points that land within Spray Size pixels of the cursor.").toStdString()),
                             ChoiceOption("fill", tr("Fill").toStdString(), tr("Every point.").toStdString()),
                             ChoiceOption("nearestPoint", tr("Nearest Point").toStdString(),
                                          tr("The point nearest the hit.").toStdString()) },
                           (int)eGeoPaintShapeSurface));
    brushOnly(createColor(tr("Foreground Color"), kGeoAttribPaintParamForegroundColor, tr("The foreground value of a color attribute."), { 1., 0., 0. }));
    brushOnly(createColor(tr("Background Color"), kGeoAttribPaintParamBackgroundColor, tr("The background value of a color attribute."), { 0., 0., 0. }));
    brushOnly(createDouble(tr("Foreground Float"), kGeoAttribPaintParamForegroundFloat, tr("The foreground value of a float attribute."), 1., -DBL_MAX, DBL_MAX));
    brushOnly(createDouble(tr("Background Float"), kGeoAttribPaintParamBackgroundFloat, tr("The background value of a float attribute."), 0., -DBL_MAX, DBL_MAX));
    brushOnly(createInt(tr("Foreground Integer"), kGeoAttribPaintParamForegroundInteger, tr("The foreground value of an integer attribute."), 1));
    brushOnly(createInt(tr("Background Integer"), kGeoAttribPaintParamBackgroundInteger, tr("The background value of an integer attribute."), 0));
    brushOnly(createDouble(tr("Radius"), kGeoAttribPaintParamRadius,
                           tr("The brush radius in world units. Ctrl+Shift and drag or wheel in the viewer to resize."), 0.1, 0., DBL_MAX));
    brushOnly(createDouble(tr("Spray Size"), kGeoAttribPaintParamSpraySize,
                           tr("The brush radius in pixels for the Screen shape, and how far from the cursor a point "
                              "may be hit when no polygon is under it."),
                           50., 0., DBL_MAX));
    brushOnly(createDouble(tr("Opacity"), kGeoAttribPaintParamOpacity, tr("The strength of a stroke at its centre."), 1., 0., 1.));
    brushOnly(createDouble(tr("Soft Edge"), kGeoAttribPaintParamSoftEdge,
                           tr("The outer part of the radius, as a fraction of it, over which the brush fades out."), 0.5, 0., 1.));
    brushOnly(createBool(tr("Connected Only"), kGeoAttribPaintParamConnectedOnly,
                         tr("Paints only the connected piece the brush hits."), false));
    brushOnly(createBool(tr("Front Face Only"), kGeoAttribPaintParamFrontFaceOnly,
                         tr("Paints only points facing the camera as the hit does."), false));
    brushOnly(createBool(tr("Visible Only"), kGeoAttribPaintParamVisibleOnly,
                         tr("Paints only points the camera sees."), false));
    brushOnly(createDouble(tr("Visibility Bias"), kGeoAttribPaintParamVisibilityBias,
                           tr("How far, in world units, an occluder must lie in front of a point to hide it from "
                              "Visible Only."),
                           0.01, 0., DBL_MAX));
    brushOnly(createDouble(tr("Opacity Pressure"), kGeoAttribPaintParamOpacityPressure,
                           tr("How much pen pressure scales the opacity: 0 ignores it, 1 scales fully."), 1., 0., 1.));
    brushOnly(createDouble(tr("Radius Pressure"), kGeoAttribPaintParamRadiusPressure,
                           tr("How much pen pressure scales the radius: 0 ignores it, 1 scales fully."), 0., 0., 1.));
    brushOnly(createBool(tr("Show Brush Path"), kGeoAttribPaintParamShowBrushPath,
                         tr("Draws the samples of the stroke being painted."), false));

    page = createKnob<KnobPage>(tr("Attributes").toStdString());
    {
        KnobRowTablePtr knob = createKnob<KnobRowTable>(tr("Attributes").toStdString());
        const std::vector<ChoiceOption> types = {
            ChoiceOption("color", tr("Color").toStdString(), tr("Three floats, painted with Foreground Color and Background Color.").toStdString()),
            ChoiceOption("float", tr("Float").toStdString(), tr("One float, painted with Foreground Float and Background Float.").toStdString()),
            ChoiceOption("integer", tr("Integer").toStdString(), tr("One integer, painted with Foreground Integer and Background Integer.").toStdString()),
        };
        knob->setColumns({ KnobRowTable::Column("Attribute Type", "type", "color", types),
                           KnobRowTable::Column("Attribute Name", "name", "attrib", std::vector<ChoiceOption>(), true) });
        knob->setDefaultValue(knob->encodeToKnobTableFormat({ { "color", "Cd" } }));
        finish(knob, kGeoAttribPaintParamAttributes,
               tr("The point attributes to paint, each a type (Color, Float or Integer, picked from a menu) and "
                  "a name. Each is created at its default (color white, float and integer 0) when the input lacks "
                  "it. Paint belongs to the attribute's name: adding, removing or reordering rows leaves it where "
                  "it is, and a new row starts unpainted under a fresh name. Renaming a painted row moves its "
                  "strokes; its type cannot change while it has paint."));
        _attributes = knob;
    }
    _resetAttribute = createButton(tr("Reset Attribute"), kGeoAttribPaintParamResetAttribute,
                                   tr("Removes the strokes and cached paint of the attribute chosen in Attribute."));

    page = createKnob<KnobPage>(tr("Symmetry").toStdString());
    brushOnly(createBool(tr("Enable Mirroring"), kGeoAttribPaintParamEnableMirroring,
                         tr("Paints each stroke a second time, reflected through the mirror plane. Where the two "
                            "passes overlap, Add and Multiply apply twice."),
                         false));
    brushOnly(createVector(tr("Origin"), kGeoAttribPaintParamOrigin, tr("A point on the mirror plane."), { 0., 0., 0. }));
    brushOnly(createVector(tr("Direction"), kGeoAttribPaintParamDirection, tr("The normal of the mirror plane."), { 1., 0., 0. }));

    page = createKnob<KnobPage>(tr("Recache").toStdString());
    _recacheMethod = createChoice(tr("Recache Method"), kGeoAttribPaintParamRecacheMethod,
                                  tr("How strokes are placed when they are replayed onto changed geometry."),
                                  { ChoiceOption("originalValues", tr("Original Values").toStdString(),
                                                 tr("Keeps each sample's recorded hit.").toStdString()),
                                    ChoiceOption("reSendRays", tr("Re-Send Rays").toStdString(),
                                                 tr("Casts each sample's view ray again at the current geometry.").toStdString()),
                                    ChoiceOption("primitiveUV", tr("Primitive UV").toStdString(),
                                                 tr("Places each sample at the same spot of the same primitive.").toStdString()),
                                    ChoiceOption("textureUV", tr("Texture UV").toStdString(),
                                                 tr("Places each sample where its uv lies on the current geometry.").toStdString()) },
                                  (int)eGeoPaintRecacheOriginalValues);
    _recacheStrokes = createButton(tr("Recache Strokes"), kGeoAttribPaintParamRecacheStrokes,
                                   tr("Replays every stroke onto the current input with Recache Method and replaces "
                                      "the point cache."));
    {
        KnobBoolPtr knob = createBool(tr("Save Point Cache To Project"), kGeoAttribPaintParamSavePointCacheToProject,
                                      tr("Stores the point cache in the project, so it need not be replayed on load."), true);
        brushOnly(knob);
        _savePointCache = knob;
    }
    _bypassPointCache = createBool(tr("Bypass Point Cache"), kGeoAttribPaintParamBypassPointCache,
                                   tr("Replays every stroke at every cook, so the paint follows an animated or "
                                      "changing input."),
                                   false);
    _updatePointCache = createBool(tr("Update Point Cache On Stroke"), kGeoAttribPaintParamUpdatePointCacheOnStroke,
                                   tr("Adds each new stroke to the point cache, and turns Bypass Point Cache off. Off, "
                                      "the cache is left alone and Bypass Point Cache should be on."),
                                   true);
    _clearStrokeHistory = createButton(tr("Clear Stroke History"), kGeoAttribPaintParamClearStrokeHistory,
                                       tr("Removes the recorded strokes and keeps their result in the point cache."));
    {
        KnobOutputFilePtr knob = createKnob<KnobOutputFile>(tr("Strokes File").toStdString());
        knob->setFileExtensions({ kGeoFileExtension });
        finish(knob, kGeoAttribPaintParamStrokesFile,
               tr("A file holding the strokes, read when the project holds none."));
        _strokesFile = knob;
    }
    _moveStrokesToFile = createButton(tr("Move Strokes To File"), kGeoAttribPaintParamMoveStrokesToFile,
                                      tr("Writes the strokes to Strokes File and removes them from the project. Without "
                                         "a path, the file goes next to the project."));
    _loadStrokesFromFile = createButton(tr("Load Strokes From File"), kGeoAttribPaintParamLoadStrokesFromFile,
                                        tr("Reads Strokes File back into the project and clears the path."));
    {
        KnobOutputFilePtr knob = createKnob<KnobOutputFile>(tr("Baked Geometry File").toStdString());
        knob->setFileExtensions({ kGeoFileExtension });
        finish(knob, kGeoAttribPaintParamBakedGeometryFile,
               tr("A file holding the point cache, read when the project holds none."));
        _bakedGeometryFile = knob;
    }
    _moveBakedGeometryToFile = createButton(tr("Move Baked Geometry To File"), kGeoAttribPaintParamMoveBakedGeometryToFile,
                                            tr("Writes the point cache to Baked Geometry File and removes it from the "
                                               "project. Without a path, the file goes next to the project."));
    _loadBakedGeometryFromFile = createButton(tr("Load Baked Geometry From File"), kGeoAttribPaintParamLoadBakedGeometryFromFile,
                                              tr("Reads Baked Geometry File back into the project and clears the path."));
    _strokeGeometry = createHidden(tr("Stroke Geometry"), kGeoAttribPaintParamStrokeGeometry, tr("The recorded strokes."));
    {
        KnobStringPtr knob = createHidden(tr("Baked Geometry"), kGeoAttribPaintParamBakedGeometry, tr("The point cache."));
        brushOnly(knob);
        _bakedGeometry = knob;
    }
    _activeStroke = createHidden(tr("Active Stroke"), kGeoAttribPaintParamActiveStroke, tr("The stroke being painted."));

    _lastTable = readTable(_attributes.lock()->getValue());
    refreshAttributeChoice();
} // GeoAttribPaint::initializeKnobs

namespace {

// The cache detail of geoPaintCacheToDetail() with the count of strokes it holds.
bool
cacheToDetail(const GeoPaintCache& cache,
              std::size_t strokeCount,
              GeoDetail* detail,
              std::string* error)
{
    GeoDetail base;
    if (!geoPaintCacheToDetail(cache, &base, error)) {
        return false;
    }
    GeoDetailBuilder builder(std::move(base));
    GeoAttributeDesc desc;
    desc.name = kStrokeCountAttribute;
    desc.storage = eGeoStorageInt64;
    desc.tupleSize = 1;
    builder.addAttribute(eGeoAttribClassDetail, desc).set<std::int64_t>(0, (std::int64_t)strokeCount);
    *detail = builder.finish();

    return true;
}

bool
cacheFromDetail(const GeoDetail& detail,
                GeoPaintCache* cache,
                std::size_t* strokeCount,
                std::string* error)
{
    *strokeCount = 0;
    const GeoAttribute* count = detail.findAttribute(eGeoAttribClassDetail, kStrokeCountAttribute);
    if (count && (count->storage() == eGeoStorageInt64) && (count->tupleSize() == 1)) {
        *strokeCount = (std::size_t)std::max<std::int64_t>(0, count->get<std::int64_t>(0));
    }

    return geoPaintCacheFromDetail(detail, cache, error);
}

// Whether the cache can stand for the first strokeCount strokes: made for pointCount points,
// with a layer of the listed type for every listed attribute those strokes paint.
bool
cacheUsable(const GeoPaintCache& cache,
            GeoIndex pointCount,
            const std::vector<GeoPaintStroke>& strokes,
            std::size_t strokeCount,
            const std::vector<GeoAttribPaintAttribute>& attributes)
{
    if ((cache.pointCount != pointCount) || (strokeCount > strokes.size())) {
        return false;
    }
    for (std::size_t i = 0; i < strokeCount; ++i) {
        const GeoAttribPaintAttribute* attribute = findListed(attributes, strokes[i].attribute);
        if (!attribute || (attribute->type != strokes[i].attribType)) {
            continue;
        }
        const auto it = cache.layers.find(attribute->name);
        if ((it == cache.layers.end()) || (it->second.type != attribute->type) || (it->second.pointCount() != pointCount)) {
            return false;
        }
    }
    for (const auto& layer : cache.layers) {
        const GeoAttribPaintAttribute* attribute = findListed(attributes, layer.first);
        if (attribute && ((attribute->type != layer.second.type) || (layer.second.pointCount() != pointCount))) {
            return false;
        }
    }

    return true;
}

// Stamps samples [begin, end) of a stroke into its stencils, placing each by method.
GeoAttribPaint::ReplayResultEnum
stampSamples(const GeoDetail& input,
             const GeoPaintMesh& mesh,
             const GeoPaintStroke& stroke,
             std::size_t begin,
             std::size_t end,
             GeoPaintRecacheEnum method,
             const GeoElementMask& paintable,
             std::vector<float>* weights,
             std::vector<float>* mirrorWeights,
             int* skippedSamples,
             const std::function<bool()>& aborted)
{
    for (std::size_t i = begin; i < end; ++i) {
        if (aborted && aborted()) {
            return GeoAttribPaint::eReplayAborted;
        }
        GeoPaintSample placed;
        if (!geoPaintPlaceSample(input, mesh, method, stroke.samples[i], &placed, stroke.spraySize)) {
            if (skippedSamples) {
                ++*skippedSamples;
            }
            continue;
        }
        geoPaintStencil(input, mesh, stroke, placed, paintable, false, weights, aborted);
        if (stroke.mirror) {
            geoPaintStencil(input, mesh, stroke, placed, paintable, true, mirrorWeights, aborted);
        }
    }
    if (aborted && aborted()) {
        return GeoAttribPaint::eReplayAborted;
    }

    return GeoAttribPaint::eReplayOK;
}

// Applies a stroke's stencils to its layer, re-created when it does not fit the input.
GeoAttribPaint::ReplayResultEnum
applyStencils(GeoPaintLayer* layer,
              const GeoPaintInput& input,
              const GeoPaintMesh& mesh,
              const GeoPaintStroke& stroke,
              std::vector<float>* weights,
              std::vector<float>* mirrorWeights,
              const std::function<bool()>& aborted)
{
    const std::size_t n = (std::size_t)mesh.pointCount();
    if ((layer->type != stroke.attribType) || ((std::size_t)layer->pointCount() != n)) {
        layer->reset(stroke.attribType, (GeoIndex)n);
    }
    weights->resize(n, 0.f);
    if (!geoPaintApplyStroke(layer, input, *weights, stroke, mesh, aborted)) {
        return GeoAttribPaint::eReplayAborted;
    }
    if (stroke.mirror) {
        mirrorWeights->resize(n, 0.f);
        if (!geoPaintApplyStroke(layer, input, *mirrorWeights, stroke, mesh, aborted)) {
            return GeoAttribPaint::eReplayAborted;
        }
    }

    return GeoAttribPaint::eReplayOK;
}

} // namespace

std::shared_ptr<const GeoAttribPaint::PaintContext>
GeoAttribPaint::getPaintContext() const
{
    std::lock_guard<std::mutex> guard(_lock);

    return _context;
}

bool
GeoAttribPaint::parseAttributes(const std::list<std::vector<std::string>>& rows,
                                std::vector<GeoAttribPaintAttribute>* attributes,
                                std::string* error)
{
    attributes->clear();
    int row = 0;
    for (const std::vector<std::string>& cells : rows) {
        ++row;
        const std::string prefix = "Attributes row " + std::to_string(row) + ": ";
        if (cells.size() < 2) {
            *error = prefix + "it needs a type and a name.";

            return false;
        }
        GeoAttribPaintAttribute attribute;
        if (cells[0] == "color") {
            attribute.type = eGeoPaintAttribColor;
        } else if (cells[0] == "float") {
            attribute.type = eGeoPaintAttribFloat;
        } else if (cells[0] == "integer") {
            attribute.type = eGeoPaintAttribInteger;
        } else {
            *error = prefix + "unknown type \"" + cells[0] + "\"; use color, float or integer.";

            return false;
        }
        attribute.name = cells[1];
        if (attribute.name.empty()) {
            *error = prefix + "the name is empty.";

            return false;
        }
        if (!isIdentifier(attribute.name)) {
            *error = prefix + "\"" + attribute.name + "\" is not a valid attribute name (letters, digits and _, not starting with a digit).";

            return false;
        }
        if (attribute.name == "P") {
            *error = prefix + "P cannot be painted.";

            return false;
        }
        if (findListed(*attributes, attribute.name)) {
            *error = prefix + "\"" + attribute.name + "\" is listed twice.";

            return false;
        }
        attributes->push_back(attribute);
    }

    return true;
}

std::list<std::vector<std::string>>
GeoAttribPaint::readTable(const std::string& value) const
{
    std::list<std::vector<std::string>> table;
    const KnobRowTablePtr knob = _attributes.lock();
    if (knob) {
        knob->decodeFromKnobTableFormat(value, &table);
    }

    return table;
}

bool
GeoAttribPaint::getAttributes(std::vector<GeoAttribPaintAttribute>* attributes,
                              std::string* error) const
{
    const KnobRowTablePtr knob = _attributes.lock();
    if (!knob) {
        attributes->clear();

        return true;
    }

    return parseAttributes(readTable(knob->getValue()), attributes, error);
}

bool
GeoAttribPaint::readStrokes(const std::string& text,
                            StrokeSet* out,
                            std::string* error) const
{
    const U64 hash = strokesHash(text);
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (_strokesMemo.strokes && (_strokesMemo.hash == hash)) {
            *out = _strokesMemo;

            return true;
        }
    }
    auto strokes = std::make_shared<std::vector<GeoPaintStroke>>();
    if (!decodeStrokes(text, strokes.get(), error)) {
        return false;
    }
    out->hash = hash;
    out->strokes = strokes;
    std::lock_guard<std::mutex> guard(_lock);
    _strokesMemo = *out;

    return true;
}

std::string
GeoAttribPaint::expandPath(const std::string& path) const
{
    std::string expanded = path;
    const AppInstancePtr app = getApp();
    if (app && app->getProject()) {
        app->getProject()->canonicalizePath(expanded);
    }

    return expanded;
}

bool
GeoAttribPaint::readFileDetail(const std::string& path,
                               std::shared_ptr<const GeoDetail>* detail,
                               std::string* error) const
{
    const std::string expanded = expandPath(path);
    const QFileInfo info(QString::fromStdString(expanded));
    if (!info.isFile()) {
        *error = "Cannot read " + expanded + ": no such file.";

        return false;
    }
    const U64 key = mix64((U64)info.size() ^ mix64((U64)info.lastModified().toMSecsSinceEpoch()));
    {
        std::lock_guard<std::mutex> guard(_lock);
        const auto it = _fileMemo.find(expanded);
        if ((it != _fileMemo.end()) && (it->second.first == key)) {
            *detail = it->second.second;

            return true;
        }
    }
    std::shared_ptr<const GeoDetail> read;
    try {
        read = std::make_shared<const GeoDetail>(geoFileRead(expanded));
    } catch (const std::exception& e) {
        *error = "Cannot read " + expanded + ": " + e.what();

        return false;
    }
    std::lock_guard<std::mutex> guard(_lock);
    _fileMemo[expanded] = std::make_pair(key, read);
    *detail = read;

    return true;
}

bool
GeoAttribPaint::currentStrokes(StrokeSet* out,
                               std::string* error) const
{
    const KnobStringPtr knob = _strokeGeometry.lock();
    const std::string text = knob ? knob->getValue() : std::string();
    const KnobOutputFilePtr file = _strokesFile.lock();
    const std::string path = file ? file->getValue() : std::string();
    if (!text.empty() || path.empty()) {
        return readStrokes(text, out, error);
    }
    std::shared_ptr<const GeoDetail> detail;
    if (!readFileDetail(path, &detail, error)) {
        return false;
    }
    std::vector<GeoPaintStroke> strokes;
    std::string decodeError;
    if (!geoPaintStrokesFromDetail(*detail, &strokes, &decodeError)) {
        *error = "Cannot read strokes from " + expandPath(path) + ": " + decodeError;

        return false;
    }

    return readStrokes(encodeStrokes(strokes), out, error);
}

bool
GeoAttribPaint::currentBaked(CacheEntry* out,
                             std::string* error) const
{
    *out = CacheEntry();
    // A queued write is what bakedGeometry is about to hold.
    std::string text;
    bool pending = false;
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (_pendingBaked) {
            text = *_pendingBaked;
            pending = true;
        }
    }
    if (!pending) {
        const KnobStringPtr knob = _bakedGeometry.lock();
        text = knob ? knob->getValue() : std::string();
    }
    GeoDetail fromText;
    std::shared_ptr<const GeoDetail> fromFile;
    U64 key = 0;
    if (!text.empty()) {
        key = strokesHash(text);
    } else {
        const KnobOutputFilePtr file = _bakedGeometryFile.lock();
        const std::string path = file ? file->getValue() : std::string();
        if (pending || path.empty()) {
            return true;
        }
        if (!readFileDetail(path, &fromFile, error)) {
            return false;
        }
        key = mix64(fromFile->contentHash());
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (_bakedMemo.second.cache && (_bakedMemo.first == key)) {
            *out = _bakedMemo.second;

            return true;
        }
    }
    if (!fromFile && !geoPaintDecodeDetail(text, &fromText, error)) {
        *error = "The saved point cache is corrupt: " + *error;

        return false;
    }
    auto cache = std::make_shared<GeoPaintCache>();
    std::size_t count = 0;
    if (!cacheFromDetail(fromFile ? *fromFile : fromText, cache.get(), &count, error)) {
        *error = "The saved point cache is corrupt: " + *error;

        return false;
    }
    out->cache = cache;
    out->strokeCount = count;
    std::lock_guard<std::mutex> guard(_lock);
    _bakedMemo = std::make_pair(key, *out);
    // What bakedGeometry or its file holds needs no write.
    _persisted = out->cache;

    return true;
}

bool
GeoAttribPaint::currentCommittedCache(CacheEntry* out) const
{
    std::lock_guard<std::mutex> guard(_lock);
    *out = _committed;

    return bool(out->cache);
}

bool
GeoAttribPaint::isPainted(const std::string& name) const
{
    StrokeSet strokes;
    std::string error;
    if (currentStrokes(&strokes, &error)) {
        for (const GeoPaintStroke& stroke : *strokes.strokes) {
            if (stroke.attribute == name) {
                return true;
            }
        }
    }
    CacheEntry committed;
    if (currentCommittedCache(&committed) && committed.cache->layers.count(name)) {
        return true;
    }

    return false;
}

void
GeoAttribPaint::insertLru(const std::shared_ptr<const GeoPaintCache>& cache,
                          std::size_t strokeCount)
{
    if (!cache) {
        return;
    }
    const std::pair<GeoIndex, U64> key(cache->pointCount, cache->strokesHash);
    for (auto it = _lru.begin(); it != _lru.end(); ++it) {
        if (it->first == key) {
            _lru.erase(it);
            break;
        }
    }
    CacheEntry entry;
    entry.cache = cache;
    entry.strokeCount = strokeCount;
    _lru.emplace_front(key, entry);
    while (_lru.size() > kLruSize) {
        _lru.pop_back();
    }
}

bool
GeoAttribPaint::encodeCache(const GeoPaintCache& cache,
                            std::size_t strokeCount,
                            std::string* encoded,
                            std::string* error)
{
    GeoDetail detail;
    if (!cacheToDetail(cache, strokeCount, &detail, error)) {
        return false;
    }
    try {
        *encoded = geoPaintEncodeDetail(detail);
    } catch (const std::exception& e) {
        *error = e.what();

        return false;
    }

    return true;
}

bool
GeoAttribPaint::decodeCache(const std::string& encoded,
                            GeoPaintCache* cache,
                            std::size_t* strokeCount,
                            std::string* error)
{
    *strokeCount = 0;
    if (encoded.empty()) {
        *cache = GeoPaintCache();

        return true;
    }
    GeoDetail detail;
    if (!geoPaintDecodeDetail(encoded, &detail, error)) {
        return false;
    }

    return cacheFromDetail(detail, cache, strokeCount, error);
}

void
GeoAttribPaint::queueCacheWrite(const CacheEntry& entry)
{
    std::string text;
    if (entry.cache) {
        std::string error;
        if (!encodeCache(*entry.cache, entry.strokeCount, &text, &error)) {
            return;
        }
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _pendingBaked = text;
        _persisted = entry.cache;
        if (entry.cache) {
            _bakedMemo = std::make_pair(strokesHash(text), entry);
        }
    }
    QMetaObject::invokeMethod(this, [this]() { applyPendingCacheWrite(); }, Qt::QueuedConnection);
}

void
GeoAttribPaint::applyPendingCacheWrite()
{
    std::optional<std::string> text;
    {
        std::lock_guard<std::mutex> guard(_lock);
        text.swap(_pendingBaked);
    }
    const KnobStringPtr knob = _bakedGeometry.lock();
    if (text && knob && (knob->getValue() != *text)) {
        knob->setValue(*text);
    }
}

void
GeoAttribPaint::setHidden(const KnobStringPtr& knob,
                          const std::string& value,
                          bool undoable)
{
    if (!knob || (knob->getValue() == value)) {
        return;
    }
    if (undoable) {
        knob->setValueFromPlugin(value, ViewSpec::all(), 0);
    } else {
        knob->setValue(value);
    }
}

void
GeoAttribPaint::writeBaked(const CacheEntry& entry,
                           bool undoable)
{
    std::string text;
    if (entry.cache) {
        std::string error;
        if (!encodeCache(*entry.cache, entry.strokeCount, &text, &error)) {
            return;
        }
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _pendingBaked.reset();
        _persisted = entry.cache;
        if (entry.cache) {
            _bakedMemo = std::make_pair(strokesHash(text), entry);
        }
    }
    setHidden(_bakedGeometry.lock(), text, undoable);
}

bool
GeoAttribPaint::coversPrefix(const CacheEntry& entry,
                             const std::vector<GeoPaintStroke>& strokes)
{
    if (!entry.cache || (entry.strokeCount > strokes.size())) {
        return false;
    }
    const std::vector<GeoPaintStroke> prefix(strokes.begin(), strokes.begin() + (std::ptrdiff_t)entry.strokeCount);

    return strokesHash(encodeStrokes(prefix)) == entry.cache->strokesHash;
}

void
GeoAttribPaint::rewriteCommitted(const std::vector<GeoPaintStroke>& strokes,
                                 const std::shared_ptr<const GeoPaintCache>& cache,
                                 std::size_t covered,
                                 bool clearActive,
                                 bool undoable)
{
    const std::string text = encodeStrokes(strokes);
    CacheEntry entry;
    if (cache) {
        auto rekeyed = std::make_shared<GeoPaintCache>(*cache);
        covered = std::min(covered, strokes.size());
        const std::vector<GeoPaintStroke> prefix(strokes.begin(), strokes.begin() + (std::ptrdiff_t)covered);
        rekeyed->strokesHash = strokesHash(encodeStrokes(prefix));
        entry.cache = rekeyed;
        entry.strokeCount = covered;
        std::lock_guard<std::mutex> guard(_lock);
        _committed = entry;
        insertLru(entry.cache, entry.strokeCount);
    }
    if (undoable) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    }
    setHidden(_strokeGeometry.lock(), text, undoable);
    // An empty strokeGeometry reads Strokes File, whose strokes the rewrite has replaced.
    const KnobOutputFilePtr strokesFile = _strokesFile.lock();
    if (text.empty() && strokesFile && !strokesFile->getValue().empty()) {
        if (undoable) {
            strokesFile->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
        } else {
            strokesFile->setValue(std::string());
        }
    }
    if (clearActive) {
        setHidden(_activeStroke.lock(), std::string(), undoable);
    }
    const KnobBoolPtr save = _savePointCache.lock();
    const KnobOutputFilePtr bakedFile = _bakedGeometryFile.lock();
    if (entry.cache && save && save->getValue() && (!bakedFile || bakedFile->getValue().empty())) {
        writeBaked(entry, undoable);
    }
    if (undoable) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
    }
}

void
GeoAttribPaint::requestRecache()
{
    ++_recacheGeneration;
    _forceReplay = true;
    getNode()->markHashDirty();
    if (getApp()) {
        getApp()->renderAllViewers(true);
    }
}

void
GeoAttribPaint::resetAllChanges()
{
    {
        std::lock_guard<std::mutex> guard(_lock);
        _committed = CacheEntry();
        _lru.clear();
        _active.reset();
        _pendingBaked.reset();
        _persisted.reset();
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    setHidden(_strokeGeometry.lock(), std::string(), true);
    setHidden(_activeStroke.lock(), std::string(), true);
    setHidden(_bakedGeometry.lock(), std::string(), true);
    for (const KnobOutputFilePtr& file : { _strokesFile.lock(), _bakedGeometryFile.lock() }) {
        if (file && !file->getValue().empty()) {
            file->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
        }
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
}

void
GeoAttribPaint::resetAttribute()
{
    const KnobChoicePtr choice = _attribute.lock();
    if (!choice) {
        return;
    }
    const std::string name = choice->getActiveEntry().id;
    StrokeSet strokes;
    std::string error;
    if (!currentStrokes(&strokes, &error)) {
        Dialogs::errorDialog(tr("Reset Attribute").toStdString(), error);

        return;
    }
    CacheEntry committed;
    const bool cached = currentCommittedCache(&committed) && coversPrefix(committed, *strokes.strokes);
    std::vector<GeoPaintStroke> kept;
    std::size_t covered = 0;
    for (std::size_t i = 0; i < strokes.strokes->size(); ++i) {
        const GeoPaintStroke& stroke = (*strokes.strokes)[i];
        if (stroke.attribute != name) {
            kept.push_back(stroke);
            if (cached && (i < committed.strokeCount)) {
                ++covered;
            }
        }
    }
    std::shared_ptr<GeoPaintCache> cache;
    if (cached) {
        cache = std::make_shared<GeoPaintCache>(*committed.cache);
        cache->layers.erase(name);
    }
    rewriteCommitted(kept, cache, covered, false, true);
}

void
GeoAttribPaint::clearStrokeHistory()
{
    CacheEntry committed;
    if (!currentCommittedCache(&committed)) {
        Dialogs::errorDialog(tr("Clear Stroke History").toStdString(),
                             tr("The node has not cooked yet, so there is no point cache to keep. View it first.").toStdString());

        return;
    }
    rewriteCommitted(std::vector<GeoPaintStroke>(), committed.cache, 0, true, true);
}

void
GeoAttribPaint::bumpDisplayRevision()
{
    ++_displayRevision;
    if (_visualize.load() && getApp()) {
        getApp()->renderAllViewers(true);
    }
}

void
GeoAttribPaint::refreshAttributeChoice()
{
    const KnobChoicePtr choice = _attribute.lock();
    if (!choice) {
        return;
    }
    std::vector<ChoiceOption> options;
    std::set<std::string> seen;
    for (const std::vector<std::string>& row : _lastTable) {
        if ((row.size() < 2) || row[1].empty() || !seen.insert(row[1]).second) {
            continue;
        }
        options.push_back(ChoiceOption(row[1], row[1], std::string()));
    }
    choice->populateChoices(options);
    if (!options.empty() && !choice->isActiveEntryPresentInEntries()) {
        choice->setValue(0);
    }
}

void
GeoAttribPaint::onAttributesTableChanged()
{
    const KnobRowTablePtr knob = _attributes.lock();
    if (!knob || _editingTable) {
        return;
    }
    std::list<std::vector<std::string>> table = readTable(knob->getValue());
    const AppInstancePtr app = getApp();
    const bool loading = app && app->getProject() && app->getProject()->isLoadingProject();
    std::vector<std::pair<std::string, std::string>> renames;
    std::string warning;
    bool reverted = false;
    if (!loading && (table.size() == _lastTable.size())) {
        const auto rowsNamed = [](const std::list<std::vector<std::string>>& rows, const std::string& name) {
            return std::count_if(rows.begin(), rows.end(), [&name](const std::vector<std::string>& row) {
                return (row.size() >= 2) && (row[1] == name);
            });
        };
        auto before = _lastTable.begin();
        for (auto after = table.begin(); after != table.end(); ++after, ++before) {
            if ((before->size() < 2) || (after->size() < 2)) {
                continue;
            }
            const std::string& oldType = (*before)[0];
            const std::string& oldName = (*before)[1];
            // A row whose name another row also held does not own that name's paint, and a name
            // still listed after the edit keeps its paint: rows are matched by name, not position.
            if ((rowsNamed(_lastTable, oldName) != 1) || !isPainted(oldName)) {
                continue;
            }
            const std::string& newName = (*after)[1];
            if ((newName == oldName) && ((*after)[0] != oldType)) {
                (*after)[0] = oldType;
                reverted = true;
                warning = "The type of \"" + oldName + "\" cannot change while it has paint; use Reset Attribute first.";
            } else if ((newName != oldName) && ((*after)[0] == oldType) && !newName.empty() && (rowsNamed(table, oldName) == 0) && (rowsNamed(table, newName) == 1) && (rowsNamed(_lastTable, newName) == 0)) {
                renames.emplace_back(oldName, newName);
            }
        }
    }
    StrokeSet strokes;
    if (!renames.empty()) {
        std::string error;
        if (!currentStrokes(&strokes, &error)) {
            // The strokes cannot follow the new name, so the row keeps the old one.
            auto before = _lastTable.begin();
            for (auto after = table.begin(); after != table.end(); ++after, ++before) {
                if ((before->size() < 2) || (after->size() < 2)) {
                    continue;
                }
                const std::pair<std::string, std::string> rename((*before)[1], (*after)[1]);
                if (std::find(renames.begin(), renames.end(), rename) != renames.end()) {
                    (*after)[1] = (*before)[1];
                }
            }
            renames.clear();
            reverted = true;
            warning = "The painted attribute cannot be renamed: " + error;
        }
    }
    if (reverted) {
        _editingTable = true;
        knob->setTable(table);
        _editingTable = false;
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _tableWarning = warning;
    }
    if (!renames.empty()) {
        std::vector<GeoPaintStroke> renamed = *strokes.strokes;
        std::vector<GeoPaintStroke> active;
        const KnobStringPtr activeKnob = _activeStroke.lock();
        std::string activeError;
        const bool hasActive = activeKnob && !activeKnob->getValue().empty() && decodeStrokes(activeKnob->getValue(), &active, &activeError);
        CacheEntry committed;
        std::shared_ptr<GeoPaintCache> cache;
        if (currentCommittedCache(&committed) && coversPrefix(committed, renamed)) {
            cache = std::make_shared<GeoPaintCache>(*committed.cache);
        }
        for (const auto& rename : renames) {
            for (GeoPaintStroke& stroke : renamed) {
                if (stroke.attribute == rename.first) {
                    stroke.attribute = rename.second;
                }
            }
            for (GeoPaintStroke& stroke : active) {
                if (stroke.attribute == rename.first) {
                    stroke.attribute = rename.second;
                }
            }
            if (cache) {
                const auto it = cache->layers.find(rename.first);
                if ((it != cache->layers.end()) && !cache->layers.count(rename.second)) {
                    GeoPaintLayer layer = std::move(it->second);
                    cache->layers.erase(it);
                    cache->layers.emplace(rename.second, std::move(layer));
                }
            }
        }
        {
            std::lock_guard<std::mutex> guard(_lock);
            _active.reset();
        }
        rewriteCommitted(renamed, cache, committed.strokeCount, false, false);
        if (hasActive) {
            setHidden(activeKnob, encodeStrokes(active), false);
        }
    }
    const KnobChoicePtr choice = _attribute.lock();
    const std::string target = choice ? choice->getActiveEntry().id : std::string();
    std::string renamedTarget;
    for (const auto& rename : renames) {
        if (target == rename.first) {
            renamedTarget = rename.second;
        }
    }
    _lastTable = table;
    refreshAttributeChoice();
    if (!renamedTarget.empty()) {
        choice->setValueFromID(renamedTarget, 0);
    }
    bumpDisplayRevision();
}

void
GeoAttribPaint::onKnobsLoaded()
{
    _lastTable = readTable(_attributes.lock()->getValue());
    refreshAttributeChoice();
}

std::string
GeoAttribPaint::defaultFilePath(const char* suffix,
                                std::string* error) const
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project || !project->hasProjectBeenSavedByUser()) {
        *error = "Save the project first: without a path, the file goes next to the project.";

        return std::string();
    }
    const std::string name = getNode()->getScriptName_mt_safe() + suffix + "." + kGeoFileExtension;

    return QDir(project->getProjectPath()).filePath(QString::fromStdString(name)).toStdString();
}

void
GeoAttribPaint::runFileButton(bool (GeoAttribPaint::*action)(std::string*),
                              const char* title)
{
    std::string error;
    if (!(this->*action)(&error)) {
        Dialogs::errorDialog(title, error);
    }
}

bool
GeoAttribPaint::moveStrokesToFile(std::string* error)
{
    const KnobStringPtr knob = _strokeGeometry.lock();
    const KnobOutputFilePtr file = _strokesFile.lock();
    const std::string text = knob->getValue();
    if (text.empty()) {
        *error = "The project holds no strokes to move.";

        return false;
    }
    StrokeSet strokes;
    if (!readStrokes(text, &strokes, error)) {
        return false;
    }
    std::string path = file->getValue();
    const bool defaulted = path.empty();
    if (defaulted) {
        path = defaultFilePath("_strokes", error);
        if (path.empty()) {
            return false;
        }
    }
    const std::string expanded = expandPath(path);
    try {
        geoFileWrite(geoPaintStrokesToDetail(*strokes.strokes), expanded);
    } catch (const std::exception& e) {
        *error = "Cannot write " + expanded + ": " + e.what();

        return false;
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _fileMemo.erase(expanded);
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    if (defaulted) {
        file->setValueFromPlugin(path, ViewSpec::all(), 0);
    }
    knob->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

    return true;
}

bool
GeoAttribPaint::loadStrokesFromFile(std::string* error)
{
    const KnobOutputFilePtr file = _strokesFile.lock();
    const std::string path = file->getValue();
    if (path.empty()) {
        *error = "Strokes File is empty.";

        return false;
    }
    std::shared_ptr<const GeoDetail> detail;
    if (!readFileDetail(path, &detail, error)) {
        return false;
    }
    std::vector<GeoPaintStroke> strokes;
    std::string decodeError;
    if (!geoPaintStrokesFromDetail(*detail, &strokes, &decodeError)) {
        *error = "Cannot read strokes from " + expandPath(path) + ": " + decodeError;

        return false;
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    _strokeGeometry.lock()->setValueFromPlugin(encodeStrokes(strokes), ViewSpec::all(), 0);
    file->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

    return true;
}

bool
GeoAttribPaint::moveBakedGeometryToFile(std::string* error)
{
    const KnobStringPtr knob = _bakedGeometry.lock();
    const KnobOutputFilePtr file = _bakedGeometryFile.lock();
    std::string text = knob->getValue();
    GeoDetail detail;
    if (!text.empty()) {
        if (!geoPaintDecodeDetail(text, &detail, error)) {
            *error = "The saved point cache is corrupt: " + *error;

            return false;
        }
    } else {
        CacheEntry committed;
        if (!currentCommittedCache(&committed)) {
            *error = "There is no point cache to move.";

            return false;
        }
        if (!cacheToDetail(*committed.cache, committed.strokeCount, &detail, error)) {
            return false;
        }
    }
    std::string path = file->getValue();
    const bool defaulted = path.empty();
    if (defaulted) {
        path = defaultFilePath("_baked", error);
        if (path.empty()) {
            return false;
        }
    }
    const std::string expanded = expandPath(path);
    try {
        geoFileWrite(detail, expanded);
    } catch (const std::exception& e) {
        *error = "Cannot write " + expanded + ": " + e.what();

        return false;
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _fileMemo.erase(expanded);
        _pendingBaked.reset();
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    if (defaulted) {
        file->setValueFromPlugin(path, ViewSpec::all(), 0);
    }
    knob->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

    return true;
}

bool
GeoAttribPaint::loadBakedGeometryFromFile(std::string* error)
{
    const KnobOutputFilePtr file = _bakedGeometryFile.lock();
    const std::string path = file->getValue();
    if (path.empty()) {
        *error = "Baked Geometry File is empty.";

        return false;
    }
    std::shared_ptr<const GeoDetail> detail;
    if (!readFileDetail(path, &detail, error)) {
        return false;
    }
    GeoPaintCache cache;
    std::size_t count = 0;
    std::string decodeError;
    if (!cacheFromDetail(*detail, &cache, &count, &decodeError)) {
        *error = "Cannot read a point cache from " + expandPath(path) + ": " + decodeError;

        return false;
    }
    std::string text;
    try {
        text = geoPaintEncodeDetail(*detail);
    } catch (const std::exception& e) {
        *error = e.what();

        return false;
    }
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    _bakedGeometry.lock()->setValueFromPlugin(text, ViewSpec::all(), 0);
    file->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
    setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

    return true;
}

bool
GeoAttribPaint::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    if (!k) {
        return false;
    }
    const std::string name = k->getName();
    if (name == kGeoAttribPaintParamRecacheStrokes) {
        requestRecache();
    } else if (name == kGeoAttribPaintParamResetAllChanges) {
        resetAllChanges();
    } else if (name == kGeoAttribPaintParamResetAttribute) {
        resetAttribute();
    } else if (name == kGeoAttribPaintParamClearStrokeHistory) {
        clearStrokeHistory();
    } else if (name == kGeoAttribPaintParamAttributes) {
        onAttributesTableChanged();
    } else if (name == kGeoAttribPaintParamMoveStrokesToFile) {
        runFileButton(&GeoAttribPaint::moveStrokesToFile, "Move Strokes To File");
    } else if (name == kGeoAttribPaintParamLoadStrokesFromFile) {
        runFileButton(&GeoAttribPaint::loadStrokesFromFile, "Load Strokes From File");
    } else if (name == kGeoAttribPaintParamMoveBakedGeometryToFile) {
        runFileButton(&GeoAttribPaint::moveBakedGeometryToFile, "Move Baked Geometry To File");
    } else if (name == kGeoAttribPaintParamLoadBakedGeometryFromFile) {
        runFileButton(&GeoAttribPaint::loadBakedGeometryFromFile, "Load Baked Geometry From File");
    } else if (name == kGeoAttribPaintParamSavePointCacheToProject) {
        const KnobBoolPtr save = _savePointCache.lock();
        const KnobOutputFilePtr bakedFile = _bakedGeometryFile.lock();
        if (save->getValue()) {
            CacheEntry committed;
            if (currentCommittedCache(&committed) && bakedFile->getValue().empty()) {
                writeBaked(committed, false);
            }
        } else {
            writeBaked(CacheEntry(), false);
        }
    } else if ((name == kGeoAttribPaintParamAttribute) || (name == kGeoAttribPaintParamDisplayGroup) || (name == kGeoAttribPaintParamGroup)) {
        if (_visualize.load()) {
            bumpDisplayRevision();
        }

        return false;
    } else {
        return false;
    }

    return true;
} // GeoAttribPaint::knobChanged

void
GeoAttribPaint::appendNodeContentHash(ContentHasher& h) const
{
    h.appendU64(_recacheGeneration.load());
}

StatusEnum
GeoAttribPaint::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    std::vector<std::string> warnings;
    const StatusEnum status = cook(args, outputDetail, errorMessage, &warnings);
    if (status != eStatusOK) {
        clearPersistentMessage(false);

        return status;
    }
    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& w : warnings) {
            text += (text.empty() ? "" : "\n") + w;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return eStatusOK;
}

GeoAttribPaint::ReplayResultEnum
GeoAttribPaint::replayStrokes(const GeoDetail& input,
                              const GeoPaintMesh& mesh,
                              const std::vector<GeoAttribPaintAttribute>& attributes,
                              const std::vector<GeoPaintStroke>& strokes,
                              std::size_t begin,
                              std::size_t end,
                              GeoPaintRecacheEnum method,
                              GeoPaintCache* cache,
                              int* skippedSamples,
                              const std::function<bool()>& aborted,
                              std::string* error)
{
    const GeoIndex n = input.pointCount();
    if (mesh.pointCount() != n) {
        if (error) {
            *error = "The paint mesh does not match the input.";
        }

        return eReplayFailed;
    }
    cache->pointCount = n;
    const std::vector<std::size_t> offsets = geoLiveOffsets(input.pointMap());
    std::map<std::string, InputValues> inputs;
    std::map<std::string, GeoElementMask> masks;
    end = std::min(end, strokes.size());
    for (std::size_t s = begin; s < end; ++s) {
        if (aborted && aborted()) {
            return eReplayAborted;
        }
        const GeoPaintStroke& stroke = strokes[s];
        const GeoAttribPaintAttribute* attribute = findListed(attributes, stroke.attribute);
        if (!attribute || (attribute->type != stroke.attribType)) {
            continue;
        }
        auto inputIt = inputs.find(attribute->name);
        if (inputIt == inputs.end()) {
            inputIt = inputs.emplace(attribute->name, readInputValues(input, offsets, *attribute)).first;
        }
        auto maskIt = masks.find(stroke.group);
        if (maskIt == masks.end()) {
            maskIt = masks.emplace(stroke.group, paintableMask(input, stroke.group)).first;
        }
        std::vector<float> weights((std::size_t)n, 0.f);
        std::vector<float> mirrorWeights;
        if (stroke.mirror) {
            mirrorWeights.assign((std::size_t)n, 0.f);
        }
        if (stampSamples(input, mesh, stroke, 0, stroke.samples.size(), method, maskIt->second, &weights, &mirrorWeights,
                         skippedSamples, aborted)
            != eReplayOK) {
            return eReplayAborted;
        }
        if (applyStencils(&cache->layers[attribute->name], inputIt->second.view(), mesh, stroke, &weights, &mirrorWeights,
                          aborted)
            != eReplayOK) {
            return eReplayAborted;
        }
    }

    return eReplayOK;
}

StatusEnum
GeoAttribPaint::cook(const GeoRenderActionArgs& args,
                     GeoDetailConstPtr* outputDetail,
                     std::string* errorMessage,
                     std::vector<std::string>* warnings)
{
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    std::function<bool()> aborted;
    if (render) {
        aborted = [render]() {
            return render->isAborted();
        };
    }
    const bool forced = _forceReplay.exchange(false);
    // An aborted cook leaves the forced replay to the next one.
    auto abortedResult = [this, forced, errorMessage]() {
        if (forced) {
            _forceReplay = true;
        }
        if (errorMessage) {
            errorMessage->clear();
        }

        return eStatusFailed;
    };
    auto fail = [this, forced, errorMessage](const std::string& message) {
        if (forced) {
            _forceReplay = true;
        }
        if (errorMessage) {
            *errorMessage = message;
        }

        return eStatusFailed;
    };

    const GeoDetailConstPtr input = args.getInputDetail(0);
    if (!input) {
        return fail("The Source input has no geometry.");
    }

    std::shared_ptr<const PaintContext> context = getPaintContext();
    const U64 inputHash = input->contentHash();
    if (!context || (context->inputHash != inputHash)) {
        auto mesh = std::make_shared<GeoPaintMesh>();
        std::string meshError;
        if (!buildGeoPaintMesh(*input, aborted, mesh.get(), &meshError)) {
            return (aborted && aborted()) ? abortedResult() : fail(meshError);
        }
        auto fresh = std::make_shared<PaintContext>();
        fresh->input = input;
        fresh->mesh = mesh;
        fresh->inputHash = inputHash;
        context = fresh;
        std::lock_guard<std::mutex> guard(_lock);
        _context = context;
    }
    const GeoPaintMesh& mesh = *context->mesh;

    std::vector<GeoAttribPaintAttribute> attributes;
    std::string error;
    if (!getAttributes(&attributes, &error)) {
        return fail(error);
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        if (!_tableWarning.empty()) {
            warnings->push_back(_tableWarning);
        }
    }
    for (const GeoAttribPaintAttribute& attribute : attributes) {
        const GeoAttribute* existing = input->findAttribute(eGeoAttribClassPoint, attribute.name);
        if (existing && !attributeMatches(*existing, attribute.type)) {
            return fail("The input's point attribute \"" + attribute.name + "\" is " + describeAttribute(*existing)
                        + ", but the Attributes table lists it as " + describeType(attribute.type) + ".");
        }
        if (input->findAttribute(eGeoAttribClassVertex, attribute.name) || input->findAttribute(eGeoAttribClassPrimitive, attribute.name)) {
            warnings->push_back("The input has a vertex or primitive attribute \"" + attribute.name
                                + "\", which shadows the painted point attribute downstream.");
        }
    }

    StrokeSet strokes;
    if (!currentStrokes(&strokes, &error)) {
        return fail(error);
    }
    const std::vector<GeoPaintStroke>& all = *strokes.strokes;
    const std::size_t total = all.size();
    const GeoIndex n = input->pointCount();
    const KnobChoicePtr methodKnob = _recacheMethod.lock();
    const GeoPaintRecacheEnum method = (GeoPaintRecacheEnum)std::clamp(methodKnob->getValue(), 0, (int)eGeoPaintRecacheTextureUV);
    const bool bypass = _bypassPointCache.lock()->getValue();
    const bool update = _updatePointCache.lock()->getValue();

    // Starting point: an exact cache, else the longest cached prefix, else nothing.
    CacheEntry base;
    bool exact = false;
    const bool replayAll = (forced || bypass) && (total > 0);
    if ((forced || bypass) && (total == 0)) {
        warnings->push_back("No strokes are stored, so there is nothing to replay: the point cache is output as it is.");
    }
    if (!replayAll) {
        std::vector<CacheEntry> candidates;
        {
            std::lock_guard<std::mutex> guard(_lock);
            for (const auto& item : _lru) {
                candidates.push_back(item.second);
            }
        }
        CacheEntry baked;
        if (!currentBaked(&baked, &error)) {
            return fail(error);
        }
        if (baked.cache) {
            candidates.push_back(baked);
        }
        for (const CacheEntry& candidate : candidates) {
            if ((candidate.strokeCount == total) && (candidate.cache->strokesHash == strokes.hash)
                && cacheUsable(*candidate.cache, n, all, total, attributes)) {
                base = candidate;
                exact = true;
                break;
            }
        }
        if (!exact) {
            std::map<std::size_t, U64> prefixHashes;
            for (const CacheEntry& candidate : candidates) {
                if ((candidate.strokeCount > total) || (base.cache && (candidate.strokeCount <= base.strokeCount))
                    || !cacheUsable(*candidate.cache, n, all, candidate.strokeCount, attributes)) {
                    continue;
                }
                auto it = prefixHashes.find(candidate.strokeCount);
                if (it == prefixHashes.end()) {
                    const std::vector<GeoPaintStroke> prefix(all.begin(), all.begin() + (std::ptrdiff_t)candidate.strokeCount);
                    it = prefixHashes.emplace(candidate.strokeCount, strokesHash(encodeStrokes(prefix))).first;
                }
                if (it->second == candidate.cache->strokesHash) {
                    base = candidate;
                }
            }
        }
    }

    CacheEntry committed;
    int skipped = 0;
    if (!update && !bypass) {
        warnings->push_back("Update Point Cache On Stroke is off: turn Bypass Point Cache on to see the strokes the point cache lacks.");
    }
    const bool frozen = !update && !bypass && !exact;
    if (exact) {
        committed = base;
    } else if (frozen && base.cache) {
        committed = base;
    } else {
        GeoPaintCache work = (base.cache && !replayAll) ? *base.cache : GeoPaintCache();
        const std::size_t from = (base.cache && !replayAll) ? base.strokeCount : 0;
        const ReplayResultEnum result = replayStrokes(*input, mesh, attributes, all, from, total, method, &work, &skipped, aborted, &error);
        if (result == eReplayAborted) {
            return abortedResult();
        }
        if (result == eReplayFailed) {
            return fail(error);
        }
        _replayedStrokes += total - from;
        work.pointCount = n;
        work.strokesHash = strokes.hash;
        committed.cache = std::make_shared<const GeoPaintCache>(std::move(work));
        committed.strokeCount = total;
    }
    if (skipped > 0) {
        warnings->push_back(std::to_string(skipped) + " stroke samples could not be placed with Recache Method "
                            + methodLabel(method) + " and were skipped.");
    }

    bool persist = false;
    bool clearBaked = false;
    {
        std::lock_guard<std::mutex> guard(_lock);
        _committed = committed;
        if (!bypass) {
            insertLru(committed.cache, committed.strokeCount);
            const bool save = _savePointCache.lock()->getValue();
            const bool toFile = !_bakedGeometryFile.lock()->getValue().empty();
            if (save && !toFile) {
                persist = (committed.cache != _persisted) && (!_persisted || !(*committed.cache == *_persisted));
                if (!persist) {
                    _persisted = committed.cache;
                }
            } else if (!save && (_persisted || (_pendingBaked && !_pendingBaked->empty()))) {
                clearBaked = true;
            }
        }
    }
    if (persist) {
        queueCacheWrite(committed);
    } else if (clearBaked || (!_savePointCache.lock()->getValue() && !_bakedGeometry.lock()->getValue().empty())) {
        queueCacheWrite(CacheEntry());
    }

    // The open stroke, stamping only the samples added since the last cook.
    std::map<std::string, GeoPaintLayer> overrides;
    const std::string activeText = _activeStroke.lock()->getValue();
    std::shared_ptr<ActiveStencil> active;
    if (!activeText.empty()) {
        std::vector<GeoPaintStroke> open;
        if (!decodeStrokes(activeText, &open, &error)) {
            return fail("The open stroke is corrupt: " + error);
        }
        const GeoPaintStroke* stroke = open.empty() ? nullptr : &open.back();
        const GeoAttribPaintAttribute* attribute = stroke ? findListed(attributes, stroke->attribute) : nullptr;
        if (attribute && (attribute->type == stroke->attribType)) {
            std::shared_ptr<ActiveStencil> previous;
            {
                std::lock_guard<std::mutex> guard(_lock);
                previous = _active;
            }
            active = std::make_shared<ActiveStencil>();
            active->inputHash = inputHash;
            active->stroke = *stroke;
            std::size_t from = 0;
            if (previous && (previous->inputHash == inputHash) && sameSettings(previous->stroke, *stroke)
                && (previous->stroke.samples.size() <= stroke->samples.size())
                && std::equal(previous->stroke.samples.begin(), previous->stroke.samples.end(), stroke->samples.begin())) {
                active->weights = previous->weights;
                active->mirrorWeights = previous->mirrorWeights;
                from = previous->stroke.samples.size();
            }
            active->weights.resize((std::size_t)n, 0.f);
            if (stroke->mirror) {
                active->mirrorWeights.resize((std::size_t)n, 0.f);
            }
            const GeoElementMask paintable = paintableMask(*input, stroke->group);
            if (stampSamples(*input, mesh, *stroke, from, stroke->samples.size(), eGeoPaintRecacheOriginalValues, paintable,
                             &active->weights, &active->mirrorWeights, nullptr, aborted)
                != eReplayOK) {
                return abortedResult();
            }
            const auto layerIt = committed.cache->layers.find(attribute->name);
            GeoPaintLayer layer = (layerIt != committed.cache->layers.end()) ? layerIt->second : GeoPaintLayer();
            const InputValues values = readInputValues(*input, geoLiveOffsets(input->pointMap()), *attribute);
            std::vector<float> weights = active->weights;
            std::vector<float> mirrorWeights = active->mirrorWeights;
            if (applyStencils(&layer, values.view(), mesh, *stroke, &weights, &mirrorWeights, aborted) != eReplayOK) {
                return abortedResult();
            }
            overrides[attribute->name] = std::move(layer);
        }
    }
    {
        std::lock_guard<std::mutex> guard(_lock);
        _active = active;
    }

    const std::shared_ptr<const GeoPaintCache> cache = committed.cache;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& builder, std::string* buildError) {
        try {
            const std::vector<std::size_t> offsets = geoLiveOffsets(input->pointMap());
            for (const GeoAttribPaintAttribute& attribute : attributes) {
                const GeoPaintLayer* layer = nullptr;
                const auto overrideIt = overrides.find(attribute.name);
                if (overrideIt != overrides.end()) {
                    layer = &overrideIt->second;
                } else if (cache) {
                    const auto it = cache->layers.find(attribute.name);
                    if (it != cache->layers.end()) {
                        layer = &it->second;
                    }
                }
                if (layer && ((layer->type != attribute.type) || (layer->pointCount() != n))) {
                    layer = nullptr;
                }
                const bool present = builder.detail().findAttribute(eGeoAttribClassPoint, attribute.name) != nullptr;
                if (present && !layer) {
                    continue;
                }
                const InputValues values = readInputValues(*input, offsets, attribute);
                const GeoPaintInput view = values.view();
                GeoAttribute* target = builder.attributeForWriting(eGeoAttribClassPoint, attribute.name);
                if (!target) {
                    target = &builder.addAttribute(eGeoAttribClassPoint, descOf(attribute));
                    if (attribute.type == eGeoPaintAttribColor) {
                        const float white[3] = { 1.f, 1.f, 1.f };
                        const std::span<const float> whiteSpan(white, 3);
                        if (target->size() == 0) {
                            target->setDefault<float>(whiteSpan);
                        } else {
                            target->fill<float>(0, target->size(), whiteSpan);
                        }
                    }
                }
                const int tuple = tupleSizeOf(attribute.type);
                for (std::size_t p = 0; p < offsets.size(); ++p) {
                    if (((p % kAbortStride) == 0) && aborted && aborted()) {
                        return eStatusFailed;
                    }
                    if (attribute.type == eGeoPaintAttribInteger) {
                        writeInt(*target, offsets[p], layer ? geoPaintCompositeInt(*layer, view, (GeoIndex)p) : view.ints[p]);
                    } else {
                        for (int c = 0; c < tuple; ++c) {
                            writeFloat(*target, offsets[p], c,
                                       layer ? geoPaintComposite(*layer, view, (GeoIndex)p, c) : view.values[p * tuple + c]);
                        }
                    }
                }
            }

            return eStatusOK;
        } catch (const std::exception& e) {
            if (buildError) {
                *buildError = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status != eStatusOK) {
        if (aborted && aborted()) {
            return abortedResult();
        }
        if (forced) {
            _forceReplay = true;
        }

        return status;
    }
    auto withOutput = std::make_shared<PaintContext>(*context);
    withOutput->output = *outputDetail;
    std::lock_guard<std::mutex> guard(_lock);
    if (!_context || (_context->inputHash == inputHash)) {
        _context = withOutput;
    }

    return eStatusOK;
} // GeoAttribPaint::cook

GeoAttribPaintInteract*
GeoAttribPaint::getInteract()
{
    if (!_interact) {
        _interact = std::make_unique<GeoAttribPaintInteract>(this);
    }

    return _interact.get();
}

KnobStringPtr
GeoAttribPaint::getStrokeGeometryKnob() const
{
    return _strokeGeometry.lock();
}

KnobStringPtr
GeoAttribPaint::getActiveStrokeKnob() const
{
    return _activeStroke.lock();
}

void
GeoAttribPaint::commitStrokes(const std::string& strokes)
{
    setHidden(_strokeGeometry.lock(), strokes, false);
    setHidden(_activeStroke.lock(), std::string(), false);
}

void
GeoAttribPaint::setVisualizationActive(bool active)
{
    if (_visualize.exchange(active) != active) {
        ++_displayRevision;
        if (getApp()) {
            getApp()->renderAllViewers(true);
        }
    }
}

U64
GeoAttribPaint::getViewerDisplayRevision() const
{
    return _visualize.load() ? _displayRevision.load() : 0;
}

GeoDetailConstPtr
GeoAttribPaint::getViewerDisplayDetail(const GeoDetailConstPtr& output) const
{
    if (!output || !_visualize.load()) {
        return output;
    }
    const KnobChoicePtr choice = _attribute.lock();
    const KnobBoolPtr displayGroup = _displayGroup.lock();
    const KnobStringPtr group = _group.groupKnob();
    if (!choice || !displayGroup || !group) {
        return output;
    }
    const std::string attribute = choice->getActiveEntry().id;
    const bool showGroup = displayGroup->getValue();
    const std::string pattern = group->getValue();
    const std::string key = attribute + '\x1f' + (showGroup ? "1" : "0") + '\x1f' + pattern;
    std::lock_guard<std::mutex> guard(_displayLock);
    if ((_displaySource != output) || (_displayKey != key) || !_displayResult) {
        _displayResult = visualize(output, attribute, showGroup, pattern);
        _displaySource = output;
        _displayKey = key;
    }

    return _displayResult;
}

GeoDetailConstPtr
GeoAttribPaint::visualize(const GeoDetailConstPtr& output,
                          const std::string& attribute,
                          bool displayGroup,
                          const std::string& group)
{
    if (!output) {
        return output;
    }
    const GeoAttribute* source = output->findAttribute(eGeoAttribClassPoint, attribute);
    if (!source || source->isArray() || (source->storage() == eGeoStorageString)) {
        return output;
    }
    const std::vector<std::size_t> offsets = geoLiveOffsets(output->pointMap());
    const bool integer = (source->storage() == eGeoStorageInt32) || (source->storage() == eGeoStorageInt64);
    std::vector<std::array<float, 3>> colours(offsets.size());
    for (std::size_t p = 0; p < offsets.size(); ++p) {
        if (integer) {
            const std::int64_t value = (source->storage() == eGeoStorageInt64) ? source->get<std::int64_t>(offsets[p])
                                                                               : source->get<std::int32_t>(offsets[p]);
            colours[p] = integerColour(value);
        } else if (source->tupleSize() >= 3) {
            colours[p] = { readFloat(*source, offsets[p], 0), readFloat(*source, offsets[p], 1), readFloat(*source, offsets[p], 2) };
        } else {
            const float grey = readFloat(*source, offsets[p], 0);
            colours[p] = { grey, grey, grey };
        }
    }
    GeoElementMask selected;
    if (displayGroup && !isBlank(group)) {
        selected = paintableMask(*output, group);
    }
    GeoDetailBuilder builder(*output);
    builder.removeAttribute(eGeoAttribClassVertex, "Cd");
    builder.removeAttribute(eGeoAttribClassPrimitive, "Cd");
    GeoAttributeDesc desc;
    desc.name = "Cd";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoColour;
    GeoAttribute& cd = builder.addAttribute(eGeoAttribClassPoint, desc);
    for (std::size_t p = 0; p < offsets.size(); ++p) {
        std::array<float, 3> c = colours[p];
        if (!selected.empty() && ((offsets[p] >= selected.size()) || !selected[offsets[p]])) {
            c = { 1.f, 0.f, 0.f };
        }
        cd.setTuple<float>(offsets[p], std::span<const float>(c.data(), 3));
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

NATRON_NAMESPACE_EXIT
