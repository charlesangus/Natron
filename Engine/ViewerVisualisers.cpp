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

#include "ViewerVisualisers.h"

#include <algorithm>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

NATRON_NAMESPACE_ENTER

namespace {

template <typename E, std::size_t N>
QString
idOf(const char* const (&ids)[N],
     E value)
{
    return QString::fromLatin1(ids[std::clamp<int>(int(value), 0, int(N) - 1)]);
}

template <typename E, std::size_t N>
E
enumOf(const QJsonObject& object,
       const char* key,
       const char* const (&ids)[N],
       E fallback)
{
    const QJsonValue value = object.value(QLatin1String(key));
    if (value.isString()) {
        const QString text = value.toString();
        for (std::size_t i = 0; i < N; ++i) {
            if (text == QLatin1String(ids[i])) {
                return E(int(i));
            }
        }
    }

    return fallback;
}

double
doubleOf(const QJsonObject& object,
         const char* key,
         double fallback)
{
    const QJsonValue value = object.value(QLatin1String(key));

    return value.isDouble() ? value.toDouble() : fallback;
}

bool
boolOf(const QJsonObject& object,
       const char* key,
       bool fallback)
{
    const QJsonValue value = object.value(QLatin1String(key));

    return value.isBool() ? value.toBool() : fallback;
}

std::string
stringOf(const QJsonObject& object,
         const char* key)
{
    const QJsonValue value = object.value(QLatin1String(key));

    return value.isString() ? value.toString().toStdString() : std::string();
}

const char* const kTypeIds[] = { "colour", "marker" };
const char* const kClassIds[] = { "auto", "point", "vertex", "primitive", "detail" };
const char* const kColourModeIds[] = { "ramped", "asIs" };
const char* const kRangeModeIds[] = { "auto", "minMax", "centerWidth" };
const char* const kOutsideIds[] = { "clamp", "rollCyclically", "blackOut" };
const char* const kReductionIds[] = { "length", "componentX", "componentY", "componentZ", "componentSum" };
const char* const kRampIds[] = { "infraRed", "viridis", "grey", "blueWhiteRed" };
const char* const kMarkerStyleIds[] = { "text", "vector" };
const char* const kVectorColourIds[] = { "fixed", "rampedLength" };
const char* const kVisibilityIds[] = { "always", "selectedOnly", "nearPointer" };

} // namespace

std::string
geoVisualisersToJson(const std::vector<GeoVisualiser>& visualisers)
{
    QJsonArray array;
    for (const GeoVisualiser& v : visualisers) {
        QJsonObject o;
        o.insert(QLatin1String("name"), QString::fromStdString(v.name));
        o.insert(QLatin1String("active"), v.active);
        o.insert(QLatin1String("type"), idOf(kTypeIds, v.type));
        o.insert(QLatin1String("attribute"), QString::fromStdString(v.attribute));
        o.insert(QLatin1String("class"), idOf(kClassIds, v.attributeClass));
        o.insert(QLatin1String("colourMode"), idOf(kColourModeIds, v.colourMode));
        o.insert(QLatin1String("rangeMode"), idOf(kRangeModeIds, v.rangeMode));
        o.insert(QLatin1String("min"), v.rangeMin);
        o.insert(QLatin1String("max"), v.rangeMax);
        o.insert(QLatin1String("centre"), v.rangeCentre);
        o.insert(QLatin1String("width"), v.rangeWidth);
        o.insert(QLatin1String("outside"), idOf(kOutsideIds, v.outside));
        o.insert(QLatin1String("reduction"), idOf(kReductionIds, v.reduction));
        o.insert(QLatin1String("ramp"), idOf(kRampIds, v.ramp));
        o.insert(QLatin1String("markerStyle"), idOf(kMarkerStyleIds, v.markerStyle));
        o.insert(QLatin1String("vectorColour"), idOf(kVectorColourIds, v.vectorColour));
        o.insert(QLatin1String("fixedColour"), QJsonArray { double(v.fixedColour[0]), double(v.fixedColour[1]), double(v.fixedColour[2]) });
        o.insert(QLatin1String("visibility"), idOf(kVisibilityIds, v.visibility));
        array.append(o);
    }

    return QJsonDocument(array).toJson(QJsonDocument::Compact).toStdString();
}

std::vector<GeoVisualiser>
geoVisualisersFromJson(const std::string& json)
{
    std::vector<GeoVisualiser> result;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(json));
    if (!document.isArray()) {
        return result;
    }
    for (const QJsonValue& entry : document.array()) {
        if (!entry.isObject()) {
            continue;
        }
        const QJsonObject o = entry.toObject();
        GeoVisualiser v;
        v.name = stringOf(o, "name");
        v.active = boolOf(o, "active", v.active);
        v.type = enumOf(o, "type", kTypeIds, v.type);
        v.attribute = stringOf(o, "attribute");
        v.attributeClass = enumOf(o, "class", kClassIds, v.attributeClass);
        v.colourMode = enumOf(o, "colourMode", kColourModeIds, v.colourMode);
        v.rangeMode = enumOf(o, "rangeMode", kRangeModeIds, v.rangeMode);
        v.rangeMin = doubleOf(o, "min", v.rangeMin);
        v.rangeMax = doubleOf(o, "max", v.rangeMax);
        v.rangeCentre = doubleOf(o, "centre", v.rangeCentre);
        v.rangeWidth = doubleOf(o, "width", v.rangeWidth);
        v.outside = enumOf(o, "outside", kOutsideIds, v.outside);
        v.reduction = enumOf(o, "reduction", kReductionIds, v.reduction);
        v.ramp = enumOf(o, "ramp", kRampIds, v.ramp);
        v.markerStyle = enumOf(o, "markerStyle", kMarkerStyleIds, v.markerStyle);
        v.vectorColour = enumOf(o, "vectorColour", kVectorColourIds, v.vectorColour);
        const QJsonArray colour = o.value(QLatin1String("fixedColour")).toArray();
        if (colour.size() == 3) {
            for (int i = 0; i < 3; ++i) {
                v.fixedColour[i] = float(colour.at(i).toDouble(v.fixedColour[i]));
            }
        }
        v.visibility = enumOf(o, "visibility", kVisibilityIds, v.visibility);
        result.push_back(v);
    }

    return result;
}

std::optional<GeoVisualiser>
firstActiveColourVisualiser(const std::vector<GeoVisualiser>& visualisers)
{
    for (const GeoVisualiser& v : visualisers) {
        if (v.active && (v.type == eGeoVisualiserColour)) {
            return v;
        }
    }

    return std::nullopt;
}

NATRON_NAMESPACE_EXIT
