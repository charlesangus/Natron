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

#ifndef Engine_Photo_PhotoImport_h
#define Engine_Photo_PhotoImport_h

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

NATRON_NAMESPACE_ENTER

class PhotoCatalog;

struct PhotoImportOptions {
    enum class Mode {
        eInPlace, ///< reference each image where it is
        eCopy, ///< copy each image (and its sidecar) under destination/dateTemplate first
    };

    /// Image files and folders; folders contribute every supported image in them.
    std::vector<std::string> sources;
    /// Descend into subfolders. Hidden files and folders (leading '.') are always skipped.
    bool recursive = true;
    Mode mode = Mode::eInPlace;
    std::string destination;
    /// Relative path under destination; {YYYY}, {YY}, {MM} and {DD} take the capture date,
    /// or the file's modification date when the image has none.
    std::string dateTemplate = "{YYYY}/{YYYY}-{MM}-{DD}";
    /// Images per transaction.
    int batchSize = 500;
    /// Once the images are in, bring the take rows of every folder that holds an imported image
    /// in line with the take project files in it, as a rescan does.
    bool syncTakes = true;
};

struct PhotoImportProgress {
    std::size_t done = 0; ///< files handled so far, whatever the outcome
    std::size_t total = 0; ///< supported files found in the sources
    std::size_t added = 0;
    std::size_t skippedDuplicates = 0; ///< copy mode: sources already in the catalog under another name
    std::string currentPath; ///< the file just handled; empty before the first
};

struct PhotoImportResult {
    std::size_t found = 0;
    std::size_t added = 0;
    std::size_t alreadyInCatalog = 0;
    std::size_t skippedDuplicates = 0; ///< copy mode: not copied, see PhotoImport
    bool cancelled = false;
    /// A failure that stopped the import; the batch in progress was rolled back.
    std::string error;
    /// "path: message" for each file that was skipped, and each whose metadata could not be read
    /// (it is still added, with empty metadata); also why the takes of a folder were not synced.
    std::vector<std::string> problems;
};

/// Adds images to a catalog. A file already in the catalog (same canonical folder and name) is
/// left as it is, so importing a folder twice adds nothing the second time.
///
/// Rows are written in transactions of batchSize images. On cancel the batch in progress is
/// committed: every file in it has been fully handled, so the catalog holds exactly the images
/// handled before the cancel. On an error the batch in progress is rolled back and, in copy mode,
/// the files copied for it are deleted, so no copy is left without a row.
///
/// Copy mode skips suspected duplicates: a source whose file name, size and capture time all match
/// an image already in the catalog is neither copied nor added. The name compared is the one the
/// image had when imported, so a copy renamed to _1 still matches. A source with no capture time
/// matches on name, size and modification time instead, the same fallback that picks the copy's
/// date folder. Different files sharing all three are treated as one.
///
/// Copying never overwrites: a name already taken in the target folder (by the image or by its
/// sidecar) gets _1, _2, ... before the extension, and the sidecar is copied under the new name.
///
/// While an import runs it owns the catalog: nothing else may use the catalog until run()
/// returns or wait() does.
class PhotoImport {
public:
    /// Return false to cancel. Called on the thread running the import.
    using ProgressCallback = std::function<bool(const PhotoImportProgress&)>;

    PhotoImport(PhotoCatalog& catalog, PhotoImportOptions options);
    /// Cancels and joins a started import.
    ~PhotoImport();

    PhotoImport(const PhotoImport&) = delete;
    PhotoImport& operator=(const PhotoImport&) = delete;

    /// Runs the import on the calling thread.
    PhotoImportResult run(const ProgressCallback& progress = ProgressCallback());

    /// Runs the import on a new thread; wait() returns its result. Fails if one is running.
    bool start(const ProgressCallback& progress = ProgressCallback());
    PhotoImportResult wait();

    /// Thread-safe. The import stops after the file it is handling. A cancelled PhotoImport stays
    /// cancelled; import again with a new one.
    void cancel() { _cancel.store(true); }
    bool cancelRequested() const { return _cancel.load(); }

    /// Lower-case extensions, no dot: every format the native Read decodes (its OIIO formats and
    /// the camera raws rawspeed decodes).
    static std::vector<std::string> supportedExtensions();

    /// Every supported image in folder (and its subfolders when recursive, hidden entries skipped),
    /// as canonical folder and file name pairs, sorted. Empty on success; otherwise why the folder
    /// could not be listed. A non-null projectFiles receives the take project files (".ntpz") met
    /// on the same walk, as folder and file name pairs, unsorted. A non-null listedFolders (which needs a
    /// non-null unlisted) receives the canonical folders listed to the end; subfolders that could not be
    /// listed are described in unlisted instead of being skipped silently.
    static std::string listImageFiles(const std::string& folder, bool recursive, std::vector<std::pair<std::string, std::string>>* files,
                                      std::vector<std::pair<std::string, std::string>>* projectFiles = nullptr,
                                      std::set<std::string>* listedFolders = nullptr, std::vector<std::string>* unlisted = nullptr);

    /// An empty string when the template only uses known fields and stays under the destination.
    static std::string checkDateTemplate(const std::string& dateTemplate);

    /// The template filled in from an ISO 8601 captureTime ("YYYY-MM-DD..."), or from
    /// fallbackTime (local time) when captureTime holds no date.
    static std::string expandDateTemplate(const std::string& dateTemplate, const std::string& captureTime, std::time_t fallbackTime);

    /// run() for a caller that already holds an ImportLease on the catalog.
    PhotoImportResult runLeased(const ProgressCallback& progress);

private:
    friend class PhotoCatalog;

    bool stopRequested() const;

    PhotoCatalog& _catalog;
    PhotoImportOptions _options;
    std::atomic<bool> _cancel { false };
    std::thread _thread;
    PhotoImportResult _threadResult;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoImport_h
