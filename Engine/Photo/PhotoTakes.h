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

#ifndef Engine_Photo_PhotoTakes_h
#define Engine_Photo_PhotoTakes_h

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

class PhotoCatalog;

/// A photo's edit lives in a sidecar project beside the image: "<image>.v001.ntpz" for the main
/// take and "<image>.<take>.v003.ntpz" for a named one. Nothing here throws; failures come back
/// as an error message, empty on success.
struct TakeName {
    std::string imagePath; ///< the image file, with its directory as given
    std::string take; ///< empty for the main take
    int version = 0; ///< at least 1; written with three digits or more

    /// The project file path: imagePath, take and version joined as above.
    std::string format() const;

    /// Letters, digits, underscore and hyphen, and not "v" followed by digits (which would read
    /// as a version). Empty is not a take name: it stands for the main take.
    static bool isValidTakeName(const std::string& name);

    /// Splits a project file path into image, take and version. The file name must start with
    /// one of knownImageNames (file names without directory; the longest match wins, so dotted
    /// image names parse) followed by ".[take.]v<three or more digits>.ntpz". With no known names
    /// the image is whatever precedes the take and version, read from the right. The result's
    /// imagePath keeps the directory of path. False, leaving *out alone, when path does not fit.
    static bool parse(const std::string& path, const std::vector<std::string>& knownImageNames, TakeName* out);
};

struct TakeVersions {
    std::string take; ///< empty for the main take
    std::vector<int> versions; ///< ascending
    std::string latestFile; ///< file name, without directory, of the highest version as found on disk
};

/// Groups the file names of one folder by the image they are project files of, each image's
/// takes ordered as listTakes orders them. A name belongs to the longest image name in
/// imageNames it parses against; names that fit none are ignored. Reads nothing, so it is safe
/// to call from the catalog without an application.
std::map<std::string, std::vector<TakeVersions>> groupTakeFiles(const std::vector<std::string>& fileNames, const std::vector<std::string>& imageNames);

/// The takes that have project files beside imagePath, the main take first and then by name,
/// each with the versions found. Files that do not parse for this image are ignored. An
/// unreadable or missing folder gives an empty list.
std::vector<TakeVersions> listTakes(const std::string& imagePath);

/// The placeholder file name that marks the Read of a take template that is re-pointed at the
/// image, besides an empty name.
extern const char* const kPhotoTemplateImagePlaceholder;

/// Builds in the empty project of app the graph a new take starts from: the template project at
/// templatePath (empty builds Read, RenderOutput with an empty purpose, and Viewer) with its Read
/// nodes re-pointed at imagePath, as createTake describes. Saves nothing. Call from the main thread.
std::string buildTakeGraph(const AppInstancePtr& app, const std::string& imagePath, const std::string& templatePath);

/// Creates the first version of a take of imagePath: the template project at templatePath (empty
/// builds Read, RenderOutput with an empty purpose, and Viewer) with its Read nodes re-pointed at
/// the image, saved as take.format() with version 1. The Read nodes re-pointed are those whose
/// file is empty or kPhotoTemplateImagePlaceholder; a template without any takes its only Read;
/// a template with none, or with several and no placeholder, is refused. An empty takeName makes
/// the main take. Refused when the take already has a file beside the image.
///
/// The project is built in a scratch app instance that is discarded afterwards, so the user's
/// open project is untouched. Call from the main thread.
std::string createTake(const std::string& imagePath, const std::string& takeName, const std::string& templatePath, TakeName* created = nullptr);

/// As above for a catalog image, starting from the Photo Default Template preference, and then
/// records the take's row (the main take's has an empty name) with latest_version 1. The file stays on disk when the catalog
/// refuses the row (a rescan finds it).
std::string createTake(PhotoCatalog& catalog, std::int64_t imageId, const std::string& takeName, TakeName* created = nullptr);

/// Whether path is a take's project file for an image that exists beside it: the file name must
/// parse (TakeName::parse) against the files of its folder, longest image name first. Reads the
/// folder only when the name already ends in a version and ".ntpz".
bool parseTakeProjectFile(const std::string& path, TakeName* take);

/// Opens the latest version of a take of imagePath as the current project of app: it closes the
/// open project through AppInstance::resetProject, so the usual prompt for a modified project
/// applies and Cancel leaves everything as it was, then loads the take into the same window and
/// marks it as that take; the catalog app holds goes with it. An empty take is the main take. *opened receives the instance, null on
/// failure. Call from the main thread.
std::string openTake(const AppInstancePtr& app, const std::string& imagePath, const std::string& take, AppInstancePtr* opened = nullptr);

/// Writes the open take's project to its current version file, then records it (recordTakeSaved).
std::string saveTake(const AppInstancePtr& app);

/// Writes the open take's project to the next version number that has no file, skipping numbers
/// that exist, makes that version current and records it. *saved receives the new name.
std::string versionUpTake(const AppInstancePtr& app, TakeName* saved = nullptr);

/// Starts the named take of the open take's image at version 1 from the open project, which then
/// becomes that take. takeName must be a valid take name and the take must not exist yet.
std::string saveAsTake(const AppInstancePtr& app, const std::string& takeName, TakeName* saved = nullptr);

/// Keeps the catalog app holds in step with a save of take: sets the take's latest_version to the
/// highest version on disk (at least take.version) and clears its thumbnails. Does nothing, and
/// succeeds, when app holds no open catalog or the catalog does not hold the image.
std::string recordTakeSaved(const AppInstancePtr& app, const TakeName& take);

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoTakes_h
