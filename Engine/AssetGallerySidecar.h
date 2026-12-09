/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Engine_AssetGallerySidecar_h
#define Engine_AssetGallerySidecar_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <optional>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QString>
#include <QStringList>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#define kAssetGallerySidecarFileName "natron-gallery.json"

NATRON_NAMESPACE_ENTER

/**
 * @brief The tags and stars of an Asset Gallery root, kept in <root>/natron-gallery.json so they
 * travel with the library:
 * {"format": 1, "assets": {"<'/'-separated path relative to root>": {"star": true, "tags": ["wood"]}}}
 *
 * Writes re-read the file and change only what the edit names, so two people editing the same
 * library lose nothing but a field both set; keys this code does not know are kept.
 */
namespace AssetGallerySidecar {

struct AssetTags {
    bool star = false;
    // Trimmed, without duplicates, sorted.
    QStringList tags;
};

typedef std::map<QString, AssetTags> AssetTagsMap;

struct LoadResult {
    AssetTagsMap assets;
    // Empty when the file was read or does not exist.
    QString error;
    // False when the file is malformed or of an unknown format: apply() then refuses to write it.
    bool editable = true;
};

struct Edit {
    QStringList relPaths;
    std::optional<bool> setStar;
    QStringList addTags;
    QStringList removeTags;
};

QString sidecarPath(const QString& root);

QStringList normalizedTags(const QStringList& tags);

LoadResult load(const QString& root);

// Returns false, with the reason in `error`, when nothing was written.
bool apply(const QString& root, const Edit& edit, QString* error);

} // namespace AssetGallerySidecar

NATRON_NAMESPACE_EXIT

#endif // Engine_AssetGallerySidecar_h
