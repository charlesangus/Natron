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

#ifndef Engine_Nodes_Geometry_GeoMaskPresets_h
#define Engine_Nodes_Geometry_GeoMaskPresets_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include <QByteArray>
#include <QString>

NATRON_NAMESPACE_ENTER

/** @brief One noise layer of a GeoMaskBuilder preset. */
struct GeoMaskPresetLayer {
    // A disabled layer is kept so the layers after it keep their index, and so their noise.
    bool enable = true;
    // GeoMaskNoiseTypeEnum.
    int noiseType = 0;
    // GeoMaskOperationEnum.
    int operation = 0;
    std::array<double, 3> scale = { 1., 1., 1. };
    double roughness = 0.5;
    // The Remap ramp's linear keys: input positions and their values, the same length.
    std::vector<double> keys = { 0., 1. };
    std::vector<double> values = { 0., 1. };
};

struct GeoMaskPreset {
    std::string name;
    std::vector<GeoMaskPresetLayer> layers;
};

/**
 * @brief Parses a preset file: a JSON object mapping each preset's name to its layers, each an
 * object with noise_type, op, scale (three numbers), roughness, keys, values and an optional
 * enable (true when absent). The presets come
 * out sorted by name. Fails, with *error set, on anything else.
 **/
bool geoMaskParsePresets(const QByteArray& json,
                         std::vector<GeoMaskPreset>* presets,
                         std::string* error);

/** @brief The presets as a preset file geoMaskParsePresets() reads back. */
QByteArray geoMaskSerializePresets(const std::vector<GeoMaskPreset>& presets);

/** @brief The presets bundled with the application, in menu order. */
const std::vector<GeoMaskPreset>& geoMaskBuiltinPresets();

/** @brief Whether @p name is a bundled preset's, which cannot be saved over or deleted. */
bool geoMaskIsBuiltinPreset(const std::string& name);

/**
 * @brief Reads the user presets at @p path. A missing file holds none. Fails, with *error naming
 * the file, when it cannot be read or parsed.
 **/
bool geoMaskReadUserPresets(const QString& path,
                            std::vector<GeoMaskPreset>* presets,
                            std::string* error);

/** @brief Writes @p presets to @p path, creating its folder. Fails, with *error naming the file. */
bool geoMaskWriteUserPresets(const QString& path,
                             const std::vector<GeoMaskPreset>& presets,
                             std::string* error);

/**
 * @brief The user preset file: GeoMaskBuilderPresets.json in the user settings folder, or the path
 * last given to geoMaskSetUserPresetPath().
 **/
QString geoMaskUserPresetPath();

// An empty path restores the user settings folder's file.
void geoMaskSetUserPresetPath(const QString& path);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMaskPresets_h
