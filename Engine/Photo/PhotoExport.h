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

#ifndef Engine_Photo_PhotoExport_h
#define Engine_Photo_PhotoExport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QTimer>

#include "Engine/EngineFwd.h"
#include "Engine/Photo/RenderOutputAttach.h"

NATRON_NAMESPACE_ENTER

class PhotoCatalog;

/**
 * @brief How an export renders a catalog image's take: which RenderOutput purposes, the output
 * settings the RenderOutputs leave unset, and where the files go. An empty string or a zero
 * number leaves the field to the RenderOutput, then to the Write's own defaults.
 *
 * The destination folder is a plain folder without tokens; a relative one is relative to the
 * image's folder, and an empty one is the image's folder. The file name template takes the
 * RenderOutput tokens ({stem}, {ext}, {purpose}, {take}, {version}, {date}) and may start with
 * '/'-separated subfolders, which take {purpose}, {stem}, {take} and {date} (yyyyMMdd) and are
 * created under the folder.
 **/
struct PhotoExportPreset {
    enum ConflictPolicy {
        eConflictOverwrite,
        eConflictSkip,
        eConflictUniqueName
    };

    std::string name;
    std::vector<std::string> purposes; ///< empty: every purpose
    std::string fileType; ///< a writable file extension
    std::string resize; ///< a kRenderOutputResize* id
    int resizeValue = 0;
    std::string colourspace; ///< a colourspace menu id
    /// With no colourspace, display-referred files are written through the display and view the
    /// active viewer shows at export time; otherwise the RenderOutput's colourspace applies.
    /// Scene-referred files never go through a view: see RenderOutputOverrides::viewTransform.
    bool matchViewer = true;
    std::string bitDepth; ///< a bit depth id, as the Write's ("8i", "16i", "32f", ...)
    int quality = 0;
    std::string folderTemplate;
    std::string fileNameTemplate;
    ConflictPolicy conflict = eConflictUniqueName;
    bool builtIn = false; ///< not stored: the built-ins are made by builtInExportPresets()

    bool operator==(const PhotoExportPreset& other) const;
    bool operator!=(const PhotoExportPreset& other) const { return !(*this == other); }

    /// The overrides for one destination folder.
    RenderOutputOverrides overrides(const std::string& folder) const;

    static const char* conflictId(ConflictPolicy policy);
    static bool conflictFromId(const std::string& id, ConflictPolicy* policy);
};

/// The file types a preset can name: the extensions the Write accepts.
std::vector<std::string> exportFileTypes();

/// The bit depth ids a preset can name. Which of them a file type holds is only known per type.
std::vector<std::string> exportBitDepths();

/// "Web JPEG 2048" and "Full TIFF 16-bit".
std::vector<PhotoExportPreset> builtInExportPresets();

/// The file the user's presets are stored in, in the user config folder.
std::string exportPresetsFile();

/// The presets as a JSON document, built-ins left out.
std::string exportPresetsToJson(const std::vector<PhotoExportPreset>& presets);

/// Parses a document exportPresetsToJson() wrote. Fields a preset lacks keep their defaults. An
/// entry that is not a valid preset (not an object, no name, an unknown conflict policy) is left
/// out, and a purpose that is not a string is dropped; each is described in *problems, as is a
/// document of a newer format version, whose presets are still read. A document that is not a
/// preset list is an error and yields no presets.
std::string exportPresetsFromJson(const std::string& json, std::vector<PhotoExportPreset>* presets,
                                  std::vector<std::string>* problems = nullptr);

/// The built-ins followed by the presets stored in file; a stored preset named like a built-in
/// replaces it in place. A file that does not exist holds no presets. The presets of a file that
/// is only partly readable are still loaded, with an error naming what was left out.
std::string loadExportPresets(const std::string& file, std::vector<PhotoExportPreset>* presets);

/// Stores the presets that are not built-ins in file, creating its folder. A file there that does
/// not parse completely is first copied beside it ("<file>.bak", "<file>.bak2", ...), named in
/// *backup, so presets the load left out are never lost; a file that cannot be read is not replaced.
std::string saveExportPresets(const std::string& file, const std::vector<PhotoExportPreset>& presets,
                              std::string* backup = nullptr);

/// The reason a folder is refused, or empty: tokens belong in the file name's subfolders.
std::string exportFolderError(const std::string& folder);

/// Splits a file name template at its last '/': returns the file name part and sets subfolders to
/// the leading '/'-separated part.
std::string splitExportFileName(const std::string& fileNameTemplate, std::string* subfolders);

/// The absolute, clean destination of one image and purpose: the folder, then the subfolders of the
/// file name template with their tokens expanded in one pass, so a value holding a token stays as
/// it is. The values are made single folder names (separators become '_', and so does a value of
/// "." or "..").
std::string expandExportFolder(const std::string& folder, const std::string& fileNameTemplate, const std::string& imagePath,
                               const std::string& purpose, const std::string& take, const std::string& date = std::string());

/// Removes the temporary files the render process pid left beside target, named as the image
/// writer names them, and returns those it could not remove.
std::vector<std::string> removeRenderTemporaries(const std::string& target, std::int64_t pid);

/**
 * @brief One catalog image to export: the latest version of one of its takes, or the default
 * template when the image has no take.
 **/
struct PhotoExportItem {
    std::int64_t imageId = 0;
    std::int64_t takeId = 0; ///< 0 when the image has no take
    std::string imagePath;
    std::string takeName; ///< empty for the main take
    int version = 0;
    std::string takeFile; ///< empty: the default template renders the image
    std::string label; ///< the image file name, and the take's name when it has one
};

/// The items for selected image tiles (each through its main take, else its first) and take
/// tiles, in that order, each image or take once. Images that are missing on disk or no longer
/// in the catalog are left out and described in *skipped.
std::string resolveExportItems(PhotoCatalog& catalog, const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds,
                               std::vector<PhotoExportItem>* items, std::vector<std::string>* skipped);

/// One item's project as an export plan needs it: its RenderOutputs, or why it could not be read.
struct PhotoExportItemOutputs {
    std::string error;
    std::vector<RenderOutputDescription> outputs;
};

/// Loads the item's take, or builds the default template graph from templatePath, in a project
/// of its own and describes its RenderOutputs. Call from the main thread.
PhotoExportItemOutputs describeExportItem(const PhotoExportItem& item, const std::string& templatePath);

/// The files an export would write, as PhotoExportJob would name them.
struct PhotoExportPlan {
    std::vector<std::string> files;
    int kept = 0; ///< existing files the skip policy would leave alone
    std::vector<std::string> problems; ///< "<label>: <message>" for each item skipped or failed
    bool cancelled = false;
};

/**
 * @brief Plans the export of items[i] from outputs[i], for the first outputs.size() items, the way
 * PhotoExportJob does, with date as {date}. Touches no project, so any thread may call
 * it; it stops early, marking the plan cancelled, once *cancel is set.
 **/
PhotoExportPlan planExport(const std::vector<PhotoExportItem>& items, const std::vector<PhotoExportItemOutputs>& outputs,
                           const PhotoExportPreset& preset, const std::string& date, const std::atomic<bool>& cancel);

/**
 * @brief Exports items through a preset. Each item is loaded into a project of its own, given
 * Write nodes after its RenderOutputs for the preset's purposes, and each Write is rendered as a
 * background render process, at most maxParallel() at once. The next output starts as soon as one
 * finishes, fails, crashes or fails to start. An item whose project has no
 * RenderOutput for any of the purposes is skipped, except that a default-template item none of
 * whose RenderOutputs carries a chosen purpose renders those without a purpose instead. The
 * "thumbnail" purpose is only exported when the preset names it.
 *
 * A file that already exists is overwritten, kept (its output is not rendered), or written under
 * the first free name "<name>_2", "<name>_3", ... as the preset says. Two outputs of one export
 * never share a file: the later one always gets a free name.
 *
 * Projects are loaded on the calling thread, one per event loop turn, only when a render slot is
 * free, so the thread stays responsive. Where the application cannot start render processes (no
 * GUI), each output renders in this process before the next step. planExport() lists the files an
 * export would write without rendering.
 *
 * Create, run and destroy on the main thread.
 **/
class PhotoExportJob : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum ItemState {
        eItemPending,
        eItemRendering,
        eItemDone,
        eItemSkipped,
        eItemFailed,
        eItemCancelled
    };

    struct ItemStatus {
        std::string label;
        ItemState state = eItemPending;
        std::vector<std::string> files; ///< written
        std::vector<std::string> kept; ///< existing files the skip policy left alone
        std::string message; ///< why the item was skipped, failed or was cancelled
        std::vector<std::string> warnings; ///< "<file name>: <warning>" for a file written short of what was asked
    };

    /// How long rendering outputs have, once cancelled, to stop before their processes are killed.
    static constexpr int kCancelGraceMs = 1500;

    /// One: a render process already spreads its frame over every core, and holds an image cache
    /// of its own sized from the whole machine's memory, so several at once oversubscribe both.
    static constexpr int kDefaultMaxParallel = 1;

    /**
     * @brief Starts the render of writer, a Write of app's project, at frame, and returns its
     * render process, or null when the Write rendered in this process or was refused. The default
     * starts a background render of app.
     **/
    typedef std::function<ProcessHandlerPtr(const AppInstancePtr& app, OutputEffectInstance* writer, int frame)> RenderLauncher;

    PhotoExportJob(const std::vector<PhotoExportItem>& items, const PhotoExportPreset& preset, QObject* parent = nullptr);
    ~PhotoExportJob() override;

    /// The project items without a take start from; empty builds the plain default graph. The
    /// photo default template setting by default.
    void setDefaultTemplate(const std::string& templatePath);
    /// The display, view and look a preset that matches the viewer writes through; empty names
    /// take the project's defaults, as does a job this is not called on.
    void setViewerTransform(const std::string& display, const std::string& view, const std::string& look);
    void setMaxParallel(int count);
    int maxParallel() const;
    void setRenderLauncher(const RenderLauncher& launcher);

    void start();
    void cancel();

    bool isStarted() const;
    bool isFinished() const;
    bool isCancelled() const;

    int itemCount() const;
    const ItemStatus& item(int index) const;

    /// Items no longer pending or rendering.
    int itemsDone() const;

    /// Every file written, in item order.
    std::vector<std::string> files() const;

    /// "<label>: <message>" for each item that failed or was skipped.
    std::vector<std::string> errors() const;

    /// "<label>: <warning>" for each warning of the items, such as a file written without an ICC
    /// profile because none matches its colours. A warning never fails its item.
    std::vector<std::string> warnings() const;

Q_SIGNALS:
    void itemChanged(int index);
    void finished();
    /// A Write of item index started rendering frame to file in a render process. Cancelling the
    /// process cancels the whole export.
    void outputRenderStarted(int index, OutputEffectInstance* writer, int frame, const ProcessHandlerPtr& process, const QString& file);

private Q_SLOTS:
    void step();
    void onCancelGraceOver();

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoExport_h
