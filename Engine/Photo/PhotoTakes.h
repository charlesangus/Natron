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
#include <functional>
#include <map>
#include <memory>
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

/// What a take's develop bake file name ends with, in place of the project file's ".ntpz".
extern const char* const kPhotoBakeSuffix;

/// The EXR a take's bake Write renders its develop to: take.format() with ".ntpz" replaced by
/// kPhotoBakeSuffix, so "<image>.v001.develop.exr" for the main take.
std::string bakeFileFor(const TakeName& take);

/// The file a bake Write whose file is currentFile renders to for take. The last version token
/// (".v" and 3 to 9 digits) of currentFile's name ends the take file's stem; what follows it,
/// before kPhotoBakeSuffix, is the Write's own tag and is kept: "<old stem>.graded.develop.exr"
/// becomes "<take stem>.graded.develop.exr". A name without a version token is all tag. No tag,
/// or a currentFile not ending in kPhotoBakeSuffix, gives bakeFileFor(take).
std::string repointedBakeFile(const std::string& currentFile, const TakeName& take);

/// Whether node is a take's bake Write: a native Write whose file ends in kPhotoBakeSuffix,
/// whether Read Back is on or not.
bool isBakeWrite(const NodePtr& node);

/// Points every bake Write of project (isBakeWrite), in groups too, at repointedBakeFile for
/// take, for a take file about to be written under take's name, so the Writes of one take keep
/// distinct files.
void repointBakeWrites(const ProjectPtr& project, const TakeName& take);

/// The placeholder file name that marks the Read of a take template that is re-pointed at the
/// image, besides an empty name.
extern const char* const kPhotoTemplateImagePlaceholder;

/// Builds in the empty project of app the graph a new take starts from: the template project at
/// templatePath with its Read nodes re-pointed at imagePath, as createTake describes, and its bake
/// Writes at the main take's version 1 (repointBakeWrites), so a template made from another
/// image's take never names that image's bake file. An empty
/// templatePath builds Read, a StillsCrop, RenderOutput with an empty purpose, and Viewer; for a
/// camera raw image the Read goes through the Develop RAW chain with a Switch (0: none, 1: DenoiseProfiled,
/// 2: RawNeuralDenoise, left unconnected when it cannot be created) before RawInputColor, and a
/// bake Write (bakeFileFor the main take's version 1) feeds the crop. Every node keeps its default
/// script name; the bake Write is told apart by isBakeWrite. That project is frames 1-1 with Lock
/// Range on, at the format the Switch outputs for a raw image and the Read's otherwise, and the
/// crop, which does not set the project format, leaves it alone. Saves nothing. Call from the main thread.
std::string buildTakeGraph(const AppInstancePtr& app, const std::string& imagePath, const std::string& templatePath);

/// Gives project the format of the prepared image of its take, the same rule as a new take's graph:
/// the denoise Switch of a raw develop, else the Read. A missing image leaves the format alone.
void syncTakeProjectFormat(const ProjectPtr& project);

/// Writes the develop a take of imagePath would start from (buildTakeGraph with templatePath, empty
/// for the built-in take) as a new project file in the temporary folder, for a develop copied from
/// an image that has no take. The file is not beside the image, so it is pasted with the image
/// given explicitly (PhotoDevelopPaste's sourceImage); the caller removes it. *outPath receives
/// its path. Builds in a scratch app instance, so the user's open project is untouched. Call from
/// the main thread.
std::string writeDefaultDevelop(const std::string& imagePath, const std::string& templatePath, std::string* outPath);

/// Creates the first version of a take of imagePath: the template project at templatePath (empty
/// builds Read, StillsCrop, RenderOutput with an empty purpose, and Viewer) with its Read nodes re-pointed at
/// the image, saved as take.format() with version 1. The Read nodes re-pointed are those whose
/// file is empty or kPhotoTemplateImagePlaceholder; a template without any takes its only Read;
/// a template with none, or with several and no placeholder, is refused. An empty takeName makes
/// the main take. Refused when the take already has a file beside the image. Its bake Writes
/// (isBakeWrite) are re-pointed at the take created (repointBakeWrites).
///
/// The project is built in a scratch app instance that is discarded afterwards, so the user's
/// open project is untouched. Call from the main thread.
std::string createTake(const std::string& imagePath, const std::string& takeName, const std::string& templatePath, TakeName* created = nullptr);

/// As above for a catalog image, and then records the take's row (the main take's has an empty
/// name) with latest_version 1. A take made without asking which template to start from passes
/// Settings::getPhotoDefaultTemplate(). The file stays on disk when the catalog refuses the row
/// (a rescan finds it).
std::string createTake(PhotoCatalog& catalog, std::int64_t imageId, const std::string& takeName, const std::string& templatePath,
                       TakeName* created = nullptr);

/// Whether path is a take's project file for an image that exists beside it: the file name must
/// parse (TakeName::parse) against the files of its folder, longest image name first. Reads the
/// folder only when the name already ends in a version and ".ntpz".
bool parseTakeProjectFile(const std::string& path, TakeName* take);

/// The version of a catalog take that the Library shows, renders, exports, copies and opens: the take
/// row's latest_version (latestVersion) of takeName beside imagePath. The catalog is the one source,
/// never a scan of the folder, so those agree on one file; take saves (recordTakeSaved) and rescans
/// keep it current. False, leaving *out alone, when latestVersion is below 1.
bool catalogTakeName(const std::string& imagePath, const std::string& takeName, int latestVersion, TakeName* out);

/// Opens take (with its version) as the current project of app: it closes the open project through
/// AppInstance::resetProjectKeepingLayout, so the usual prompt for a modified project applies, Cancel
/// leaves everything as it was and the window's panes stay put, then loads the take into the same
/// window and marks it as that take; the
/// catalog app holds goes with it. *opened receives the instance, null on failure. Call from the
/// main thread. Returns openTakeCancelled() when the user cancels closing the open project.
std::string openTake(const AppInstancePtr& app, const TakeName& take, AppInstancePtr* opened = nullptr);

/// The error openTake returns when the user keeps the open project.
const std::string& openTakeCancelled();

/// Writes the open take's project to its current version file, then records it (recordTakeSaved).
std::string saveTake(const AppInstancePtr& app);

/// Writes the open take's project to the next version number that has no file, skipping numbers
/// that exist, makes that version current and records it. *saved receives the new name. The open
/// project's bake Writes are re-pointed at the new version (repointBakeWrites), and back when no
/// file is written; a file written whose catalog record fails keeps them on the new version.
std::string versionUpTake(const AppInstancePtr& app, TakeName* saved = nullptr);

/// Starts the named take of the open take's image at version 1 from the open project, which then
/// becomes that take. takeName must be a valid take name and the take must not exist yet. The open
/// project's bake Writes are re-pointed at the new take (repointBakeWrites), and back when no file
/// is written; a file written whose catalog record fails keeps them on the new take.
std::string saveAsTake(const AppInstancePtr& app, const std::string& takeName, TakeName* saved = nullptr);

/// Keeps the catalog app holds in step with a save of take: sets the take's latest_version to the
/// highest version on disk (at least take.version) and clears its thumbnails. Does nothing, and
/// succeeds, when app holds no open catalog or the catalog does not hold the image. While another
/// holder (a Library job) has the catalog, the record is queued on a worker thread through
/// PhotoCatalog::runQueuedWrite and lands once it lets go; that also succeeds here. Queued records
/// run one at a time in save order, and each reads the version from disk as it lands, so the
/// catalog ends at the latest version on disk whatever order they land in. Each record that lands
/// is reported to the take-saved observer (setTakeSavedObserver).
std::string recordTakeSaved(const AppInstancePtr& app, const TakeName& take);

/// Waits up to msecs for every queued take record (recordTakeSaved) to land; false on timeout.
bool waitForTakeRecords(int msecs);

/// Installs the one process-wide observer of take saves, replacing the previous one; an empty
/// function removes it. recordTakeSaved calls it once the catalog holds the save, on the thread
/// that wrote the record (a worker when the record waited behind a job), with the take's imagePath
/// as the catalog holds it. It runs under a lock this function also takes, so once this returns
/// the previous observer is not running and never runs again. It must return quickly and must not
/// call setTakeSavedObserver.
void setTakeSavedObserver(std::function<void(const TakeName&)> observer);

/// A catalog tile a develop is pasted onto.
struct PasteDevelopTarget {
    std::int64_t imageId = 0; ///< ignored when takeId is set
    std::int64_t takeId = 0; ///< 0: imageId's current take (PhotoCatalog::defaultTake), or its main take when it has none; otherwise this take
};

/// What a paste wrote, which undoPaste() takes back.
struct PasteDevelopBatch {
    struct Version {
        std::int64_t imageId = 0;
        std::string label; ///< the image file name, and the take's name when it has one
        TakeName take; ///< the version written
        bool hadRow = false; ///< the catalog held the take before the paste
        int previousLatest = 0; ///< the take's latest version in the catalog before the paste
        std::int64_t mtime = 0; ///< the file's as written, in PhotoCatalog::modificationTime() units
        bool open = false; ///< the take is the project open in a window, which was left as it was
    };

    std::string sourceTakeFile;
    std::string catalogPath; ///< PhotoCatalog::path() of the catalog the targets were read from
    std::vector<Version> versions;
    std::vector<std::string> skipped; ///< "<label>: <why>" for each target nothing was written for
};

/**
 * @brief Pastes the graph of one take onto catalog tiles, one target per step(). Each target gets
 * the whole source project as the next version of its take, numbered past the catalog's latest
 * version and every version on disk, never replacing a file. The Read nodes whose file is the
 * source image are re-pointed at the target's image; a source with no such Read is refused, as
 * every version would read the source image. The bake Writes (isBakeWrite) are re-pointed at
 * the version written (repointBakeWrites), so each version bakes to its own file. Every other file
 * parameter keeps naming the same file: a path relative to the source's folder, bare or through
 * [Project] or a variable resting on it, is written absolute. A target whose image is missing, or that is the source take
 * itself, is skipped and described; one naming the same take as an earlier target is left out.
 * A target that is the take open in a window is written all the same and marked open: the window
 * is not reloaded.
 *
 * Each step() reads its target from the catalog, so a long selection never stalls one event-loop
 * turn. Writes no catalog row: recordPaste() does that once the files are written. Create, step
 * and destroy on the main thread; catalog must outlive the object.
 **/
class PhotoDevelopPaste {
public:
    /// Loads sourceTakeFile into a project of its own; the targets are read from catalog by step().
    /// An empty sourceImage takes the source image from sourceTakeFile's name, which must be a take
    /// beside its image (parseTakeProjectFile). Otherwise sourceTakeFile may lie anywhere (as
    /// writeDefaultDevelop's file does), its Reads of sourceImage are the ones re-pointed, and no
    /// target is skipped as the source take.
    PhotoDevelopPaste(PhotoCatalog& catalog, const std::string& sourceTakeFile, const std::vector<PasteDevelopTarget>& targets,
                      const std::string& sourceImage = std::string());
    ~PhotoDevelopPaste();
    PhotoDevelopPaste(const PhotoDevelopPaste&) = delete;
    PhotoDevelopPaste& operator=(const PhotoDevelopPaste&) = delete;

    /// Why the paste stopped: the source cannot be pasted, or a catalog read failed. The versions
    /// written before it stay in batch().
    const std::string& error() const;

    /// Targets given, and those handled so far, skipped ones included.
    int count() const;
    int done() const;

    /// Reads the next target and writes its version; false once every target is done or error()
    /// is set.
    bool step();

    const PasteDevelopBatch& batch() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/// Records each version of batch in catalog: its take's latest version (the highest on disk, at
/// least the version written) and cleared thumbnails, so the tiles render the new version. Every
/// call goes through PhotoCatalog::runQueuedWrite, so a worker thread may record while the GUI
/// thread reads. Returns the first error; the versions after it are still recorded. A batch made
/// in another catalog is refused, its image ids naming other images there.
std::string recordPaste(PhotoCatalog& catalog, const PasteDevelopBatch& batch);

/// PhotoDevelopPaste over every target, then recordPaste() of what was written, even when the
/// paste stopped early. Returns the paste's error, else the recording's. *batch receives what was
/// written. sourceImage is PhotoDevelopPaste's. Call from the main thread.
std::string pasteDevelop(PhotoCatalog& catalog, const std::string& sourceTakeFile, const std::vector<PasteDevelopTarget>& targets,
                         PasteDevelopBatch* batch, const std::string& sourceImage = std::string());

/// Takes a paste back: deletes each take file it wrote, never a bake file, and returns its take's
/// catalog row to the highest version left on disk, or to the row as it was when no file is left,
/// removing a row the paste added. A file modified since the paste is kept, its row untouched, and
/// described in *problems, as is a file that cannot be deleted. Catalog calls go through runQueuedWrite, as
/// recordPaste's do. Returns the first catalog error. A batch made in another catalog is refused
/// before any file is touched.
std::string undoPaste(PhotoCatalog& catalog, const PasteDevelopBatch& batch, std::vector<std::string>* problems = nullptr);

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoTakes_h
