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

#ifndef Serialization_Yaml_CatalogueIndexYaml_h
#define Serialization_Yaml_CatalogueIndexYaml_h

#include "Global/Macros.h"

#include <string>
#include <string_view>
#include <vector>

#include "Serialization/Yaml/YamlScalars.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {

inline constexpr std::string_view kCatalogueIndexYamlFormat = "natron-render-catalogue";

inline constexpr int kCatalogueIndexFormatVersion = 1;

/**
 * @brief One render catalogue entry as index.yaml records it. Paths are relative to the
 * catalogue folder.
 **/
struct CatalogueIndexEntry {
    std::string id;
    std::string name;
    bool autoSnap = false;
    bool starred = false;
    std::string notes;
    // Milliseconds since the epoch, UTC.
    long long createdAt = 0;
    std::string sourceNodeId;
    std::string sourceNodeName;
    double frame = 0.;
    int view = 0;
    double renderMs = 0.;
    int width = 0;
    int height = 0;
    double pixelAspectRatio = 1.;
    // "complete", "stopped" or "failed".
    std::string status;
    std::string statusMessage;
    bool incomplete = false;
    std::string imagePath;
    std::string thumbnailPath;
    std::string graphPath;
    std::vector<std::string> layers;

    bool operator==(const CatalogueIndexEntry&) const = default;
};

struct CatalogueAutoOptions {
    bool enabled = false;
    // At most one automatic snapshot per limitSeconds.
    double limitSeconds = 10.;
    // How long after the last edit an automatic snapshot may be taken.
    double waitSeconds = 2.;

    bool operator==(const CatalogueAutoOptions&) const = default;
};

struct CatalogueIndex {
    int formatVersion = kCatalogueIndexFormatVersion;
    CatalogueAutoOptions autoOptions;
    std::vector<CatalogueIndexEntry> entries;

    bool operator==(const CatalogueIndex&) const = default;
};

/**
 * @brief The index as a header document followed by one YAML document per entry.
 **/
std::string encodeCatalogueIndexYaml(const CatalogueIndex& index);

/**
 * @brief Reads an index. An entry document that does not parse or lacks a required key is skipped
 * with a warning, so that an index cut short by a crash still gives every entry written before the
 * cut. Throws YamlError when the header is not a catalogue index header and YamlNewerFormatError
 * for a newer format version.
 **/
CatalogueIndex decodeCatalogueIndexYaml(std::string_view text, YamlWarnings* warnings = nullptr);

} // namespace Serialization
NATRON_NAMESPACE_EXIT

#endif // Serialization_Yaml_CatalogueIndexYaml_h
