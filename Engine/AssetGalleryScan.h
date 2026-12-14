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

#ifndef Engine_AssetGalleryScan_h
#define Engine_AssetGalleryScan_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QString>
#include <QStringList>
#include <QtGlobal>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Finds the USD assets under an Asset Gallery root from file and folder names alone; no USD
 * file is ever opened.
 *
 * A folder D holding D/<basename D>.usd (else .usda, else .usdc) is a component, listed once by its
 * top file; the scan does not descend into it apart from reading <name>_<variant>.usd files in its
 * ComponentLayout::kVariantLayersDirectory folder.
 * Every other USD file is a plain file, except <stem>_layer<N>.<ext> beside <stem>.<ext>.
 */
namespace AssetGalleryScan {

enum class AssetKind {
    Component,
    File,
    VariantLayer
};

struct AssetEntry {
    // The root as passed to scanRoot.
    QString root;
    // '/'-separated, relative to root: the top file for a component, the file itself otherwise.
    QString relPath;
    AssetKind kind = AssetKind::File;
    // For a variant layer, "<component> · <variant>".
    QString name;
    // Empty except for variant layers.
    QString variant;
    // Absolute; empty when the asset has no thumbnail file.
    QString thumbnailPath;
    // For a variant layer, the relPath of its component's top file; empty otherwise.
    QString componentRelPath;
    // Milliseconds since the epoch. A component takes the newer of its top file's and thumbnail's,
    // so republishing only the thumbnail still reads as a change.
    qint64 mtime = 0;
    // The thumbnail file's own modification time, 0 without one; it keys the thumbnail cache.
    qint64 thumbnailMtime = 0;
    qint64 size = 0;
};

struct ScanReport {
    bool rootMissing = false;
    bool rootUnreadable = false;
    // Absolute paths of the folders under the root that could not be listed.
    QStringList unreadableDirs;
    // One readable line per problem above.
    QStringList errors;
    bool cancelled = false;
    std::size_t dirsVisited = 0;
};

typedef std::function<void(std::vector<AssetEntry>&& batch)> BatchCallback;

// Expands a leading '~', makes each path absolute and canonical (cleaned when it does not exist) and
// drops later duplicates.
QStringList canonicalRoots(const QStringList& roots);

// The roots in `roots` strictly inside `root`; scanning `root` skips them, as they own their subtree.
QStringList nestedRoots(const QString& root, const QStringList& roots);

/**
 * @brief Walks `root` and hands the entries found to `onBatch`, `batchSize` at a time or after
 * `batchIntervalMs`, whichever comes first, from the calling thread.
 *
 * Symbolic links are followed, each canonical folder is listed at most once, and hidden entries are
 * skipped. Once `cancelled` is set the walk returns without listing anything further and without
 * flushing the entries it holds; the caller is expected to drop what it already received.
 */
ScanReport scanRoot(const QString& root,
                    const QStringList& skipRoots,
                    const std::atomic<bool>& cancelled,
                    const BatchCallback& onBatch,
                    std::size_t batchSize = 200,
                    int batchIntervalMs = 50);

/**
 * @brief How a File knob spells absPath: through the longest of pathVariables (name to absolute
 * folder, as Project::getPathVariableTargets() gives them) whose folder holds it, as
 * "[Name]/rest", else absPath itself, cleaned.
 *
 * Unlike Project::simplifyPath(), a variable only applies to paths inside its folder: "/a/proj"
 * does not turn "/a/project2/x.usd" into "[Project]ect2/x.usd". The path and the folders are
 * compared with symbolic links resolved where they exist, since the scan hands out canonical paths
 * while a project is often opened through a link.
 */
QString fileKnobValue(const std::map<std::string, std::string>& pathVariables,
                      const QString& absPath);

// fileKnobValue() with the project's path variables; absPath itself without a project, or while
// an unsaved project leaves [Project] empty.
QString fileKnobValue(const ProjectPtr& project,
                      const QString& absPath);

/**
 * @brief A node script name for an asset called name: ASCII letters, digits and single
 * underscores, accents dropped from accented letters, a 'p' before a leading digit and an
 * underscore after a Python keyword. "Asset" when nothing is left.
 */
QString nodeNameForAsset(const QString& name);

} // namespace AssetGalleryScan

NATRON_NAMESPACE_EXIT

#endif // Engine_AssetGalleryScan_h
