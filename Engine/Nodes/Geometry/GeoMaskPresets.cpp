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

#include "GeoMaskPresets.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
#include <QStandardPaths>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kBuiltinResource = ":/GeoMask/GeoMaskBuilderPresets.json";
const char* const kUserFileName = "GeoMaskBuilderPresets.json";
constexpr int kNoiseTypeCount = 3;
constexpr int kOperationCount = 7;

// The bundled presets' menu order; any other bundled preset follows, by name.
const char* const kBuiltinOrder[] = {
    "streaks_0",
    "streaks_1",
    "scales_0",
    "scales_1",
    "patches_0",
    "patches_1",
    "islands_0",
    "islands_1",
    "spread_0",
    "spread_1",
};

std::mutex&
pathLock()
{
    static std::mutex lock;

    return lock;
}

QString&
pathOverride()
{
    static QString path;

    return path;
}

bool
numberArray(const QJsonValue& value,
            std::vector<double>* out)
{
    if (!value.isArray()) {
        return false;
    }
    out->clear();
    for (const QJsonValue& v : value.toArray()) {
        if (!v.isDouble() || !std::isfinite(v.toDouble())) {
            return false;
        }
        out->push_back(v.toDouble());
    }

    return true;
}

bool
parseLayer(const QJsonValue& value,
           GeoMaskPresetLayer* layer,
           std::string* error)
{
    if (!value.isObject()) {
        *error = "a layer is not an object";

        return false;
    }
    const QJsonObject o = value.toObject();
    const QJsonValue type = o.value(QString::fromUtf8("noise_type"));
    const QJsonValue op = o.value(QString::fromUtf8("op"));
    const QJsonValue roughness = o.value(QString::fromUtf8("roughness"));
    if (!type.isDouble() || !op.isDouble() || !roughness.isDouble()) {
        *error = "a layer lacks noise_type, op or roughness";

        return false;
    }
    layer->noiseType = type.toInt(-1);
    layer->operation = op.toInt(-1);
    if ((layer->noiseType < 0) || (layer->noiseType >= kNoiseTypeCount) || (layer->operation < 0) || (layer->operation >= kOperationCount)) {
        *error = "a layer's noise_type or op is out of range";

        return false;
    }
    layer->roughness = roughness.toDouble();
    const QJsonValue enable = o.value(QString::fromUtf8("enable"));
    if (!enable.isUndefined() && !enable.isBool()) {
        *error = "a layer's enable is not true or false";

        return false;
    }
    layer->enable = enable.toBool(true);
    std::vector<double> scale;
    if (!numberArray(o.value(QString::fromUtf8("scale")), &scale) || (scale.size() != 3)) {
        *error = "a layer's scale is not three numbers";

        return false;
    }
    std::copy(scale.begin(), scale.end(), layer->scale.begin());
    if (!numberArray(o.value(QString::fromUtf8("keys")), &layer->keys) || !numberArray(o.value(QString::fromUtf8("values")), &layer->values) || layer->keys.empty() || (layer->keys.size() != layer->values.size())) {
        *error = "a layer's keys and values are not two lists of numbers of the same length";

        return false;
    }

    return true;
}

QJsonArray
numbers(const double* begin,
        const double* end)
{
    QJsonArray a;
    for (const double* v = begin; v != end; ++v) {
        a.append(*v);
    }

    return a;
}

std::vector<GeoMaskPreset>
loadBuiltins()
{
    std::vector<GeoMaskPreset> parsed;
    QFile file(QString::fromUtf8(kBuiltinResource));
    std::string error;
    if (!file.open(QIODevice::ReadOnly) || !geoMaskParsePresets(file.readAll(), &parsed, &error)) {
        return parsed;
    }
    std::vector<GeoMaskPreset> ordered;
    for (const char* name : kBuiltinOrder) {
        const auto it = std::find_if(parsed.begin(), parsed.end(), [name](const GeoMaskPreset& p) { return p.name == name; });
        if (it != parsed.end()) {
            ordered.push_back(*it);
            parsed.erase(it);
        }
    }
    ordered.insert(ordered.end(), parsed.begin(), parsed.end());

    return ordered;
}
} // anonymous namespace

bool
geoMaskParsePresets(const QByteArray& json,
                    std::vector<GeoMaskPreset>* presets,
                    std::string* error)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        *error = parseError.errorString().toStdString();

        return false;
    }
    if (!doc.isObject()) {
        *error = "the file is not a JSON object of presets";

        return false;
    }
    std::vector<GeoMaskPreset> out;
    const QJsonObject root = doc.object();
    for (QJsonObject::const_iterator it = root.constBegin(); it != root.constEnd(); ++it) {
        GeoMaskPreset preset;
        preset.name = it.key().toStdString();
        if (preset.name.empty() || !it.value().isArray()) {
            *error = "preset \"" + preset.name + "\" is not a list of layers";

            return false;
        }
        for (const QJsonValue& layerValue : it.value().toArray()) {
            GeoMaskPresetLayer layer;
            std::string layerError;
            if (!parseLayer(layerValue, &layer, &layerError)) {
                *error = "preset \"" + preset.name + "\": " + layerError;

                return false;
            }
            preset.layers.push_back(layer);
        }
        out.push_back(std::move(preset));
    }
    std::sort(out.begin(), out.end(), [](const GeoMaskPreset& a, const GeoMaskPreset& b) { return a.name < b.name; });
    *presets = std::move(out);

    return true;
}

QByteArray
geoMaskSerializePresets(const std::vector<GeoMaskPreset>& presets)
{
    QJsonObject root;
    for (const GeoMaskPreset& preset : presets) {
        QJsonArray layers;
        for (const GeoMaskPresetLayer& layer : preset.layers) {
            QJsonObject o;
            o.insert(QString::fromUtf8("enable"), layer.enable);
            o.insert(QString::fromUtf8("noise_type"), layer.noiseType);
            o.insert(QString::fromUtf8("op"), layer.operation);
            o.insert(QString::fromUtf8("scale"), numbers(layer.scale.data(), layer.scale.data() + layer.scale.size()));
            o.insert(QString::fromUtf8("roughness"), layer.roughness);
            o.insert(QString::fromUtf8("keys"), numbers(layer.keys.data(), layer.keys.data() + layer.keys.size()));
            o.insert(QString::fromUtf8("values"), numbers(layer.values.data(), layer.values.data() + layer.values.size()));
            layers.append(o);
        }
        root.insert(QString::fromStdString(preset.name), layers);
    }

    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

const std::vector<GeoMaskPreset>&
geoMaskBuiltinPresets()
{
    static const std::vector<GeoMaskPreset> presets = loadBuiltins();

    return presets;
}

bool
geoMaskIsBuiltinPreset(const std::string& name)
{
    const std::vector<GeoMaskPreset>& builtins = geoMaskBuiltinPresets();

    return std::any_of(builtins.begin(), builtins.end(), [&name](const GeoMaskPreset& p) { return p.name == name; });
}

bool
geoMaskReadUserPresets(const QString& path,
                       std::vector<GeoMaskPreset>* presets,
                       std::string* error)
{
    presets->clear();
    if (!QFileInfo::exists(path)) {
        return true;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = path.toStdString() + ": " + file.errorString().toStdString();

        return false;
    }
    std::string parseError;
    if (!geoMaskParsePresets(file.readAll(), presets, &parseError)) {
        *error = path.toStdString() + ": " + parseError;

        return false;
    }

    return true;
}

bool
geoMaskWriteUserPresets(const QString& path,
                        const std::vector<GeoMaskPreset>& presets,
                        std::string* error)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        *error = path.toStdString() + ": cannot create its folder";

        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || (file.write(geoMaskSerializePresets(presets)) < 0) || !file.commit()) {
        *error = path.toStdString() + ": " + file.errorString().toStdString();

        return false;
    }

    return true;
}

QString
geoMaskUserPresetPath()
{
    {
        std::lock_guard<std::mutex> guard(pathLock());
        if (!pathOverride().isEmpty()) {
            return pathOverride();
        }
    }

    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + QString::fromUtf8("/") + QString::fromUtf8(kUserFileName);
}

void
geoMaskSetUserPresetPath(const QString& path)
{
    std::lock_guard<std::mutex> guard(pathLock());
    pathOverride() = path;
}

NATRON_NAMESPACE_EXIT
