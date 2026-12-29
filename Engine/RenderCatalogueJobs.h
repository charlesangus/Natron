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

#ifndef Engine_RenderCatalogueJobs_h
#define Engine_RenderCatalogueJobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QtCore/QObject>
#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/EngineFwd.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectI.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Adds a live catalogue entry for each writer render and for each render a node asks for
 * straight into the catalogue, and fills it in as the render goes.
 *
 * A writer render's entry follows the frame nearest the timeline's frame (else the first),
 * read back from the file once written; a stopped render keeps the last frame written.
 * One per app: forApp().
 **/
class RenderCatalogueJobs
    : public QObject,
      public std::enable_shared_from_this<RenderCatalogueJobs> {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit RenderCatalogueJobs(AppInstance* app);

    ~RenderCatalogueJobs() override;

    // The app's watcher, made on first use and dropped with the app.
    static std::shared_ptr<RenderCatalogueJobs> forApp(AppInstance* app);

    /**
     * @brief Called by AppInstance for each writer render it starts, before the render runs.
     * process is null and savePath empty for a render in this process.
     **/
    static void notifyRenderStarted(AppInstance* app,
                                    const AppInstance::RenderWork& work,
                                    const ProcessHandlerPtr& process,
                                    const QString& savePath);

    /**
     * @brief The catalogue entries go to: the one set, else the project's, loaded on first use
     * from the project file or folder it was opened from, with what a work folder holds on top.
     *
     * It follows the project: a save the user asks for puts it in the project file, and a close
     * drops it with what was not saved. After a crash, the auto-save restored names the work
     * folder, so the snapshots taken since the last save come back.
     **/
    std::shared_ptr<RenderCatalogue> catalogue();

    /**
     * @brief The catalogue a save of the project must put in the project file: the one in use, or
     * the project's when the file or folder it was opened from holds one. Null when there is none.
     **/
    std::shared_ptr<RenderCatalogue> catalogueToSave();

    void setCatalogue(const std::shared_ptr<RenderCatalogue>& catalogue);

    // The catalogue if one is set or made, without making one.
    std::shared_ptr<RenderCatalogue> currentCatalogue() const;

    /**
     * @brief A reader of the entry's image, outside the project: it is never saved, has no node
     * graph item and reads the stored pixels as they are. One per entry, shared by every viewer
     * side showing it, and destroyed with the entry. Null when the entry has no image on disk.
     * Null too while an image kept only in the project file is copied out on a pool thread;
     * snapshotImageReady() tells when to ask again. Main thread only.
     **/
    NodePtr snapshotReader(const std::string& entryId);

    // Whether writer renders add entries. On in an interactive session, off in a headless one,
    // where a render process would otherwise add entries its parent adds too.
    void setEnabled(bool enabled);
    bool isEnabled() const;

    /**
     * @brief Adds a live entry for the render of work, unless its writer writes no image. Returns
     * the entry's id, empty when none was added. Main thread.
     **/
    std::string watchRender(const AppInstance::RenderWork& work,
                            const ProcessHandlerPtr& process,
                            const QString& savePath);

    /**
     * @brief Renders node at frame and view, every layer at full resolution, into a new entry on a
     * worker, with the graph state captured now. Returns the entry's id, empty on failure. Main thread.
     **/
    std::string startNodeRender(const NodePtr& node,
                                double frame,
                                ViewIdx view,
                                std::string* error = nullptr);

    struct NodeRenderOptions {
        bool autoSnap = false;
        // Encodes the thumbnail; the project's default display when null.
        ProjectColorManagement::DisplayProcessorPtr display;
        // The graph state to keep with the entry; captured at the call when empty.
        std::vector<std::byte> graph;
        // When set, the entry keeps this float image as the viewer shows it, rendering nothing.
        ImagePtr shown;
        // shown's format in its pixel coordinates; shown's bounds when null.
        RectI shownFormat;
        double shownPixelAspectRatio = 1.;
        // shown is a pass before the render's last.
        bool shownIncomplete = false;
        // See RenderCatalogueCapture::SnapRequest.
        RectI shownRoD;
        unsigned int shownMipmapLevel = 0;
    };

    std::string startNodeRender(const NodePtr& node,
                                double frame,
                                ViewIdx view,
                                const NodeRenderOptions& options,
                                std::string* error = nullptr);

    // Stops the render filling the entry: aborts a render in this process, cancels a render process.
    bool stopJob(const std::string& entryId);

    bool isJobRunning(const std::string& entryId) const;

    // Blocks until no render fills an entry, or timeoutMs passes (-1 waits for ever); false on timeout.
    bool waitForIdle(int timeoutMs = -1);

    struct Job;

Q_SIGNALS:
    // catalogue() returns another catalogue, or will make a new one on its next call.
    void catalogueChanged();
    // The entry's snapshot reader was destroyed with the entry.
    void snapshotRemoved(const QString& entryId);
    // The entry's image, copied out of the project file, can be read now.
    void snapshotImageReady(const QString& entryId);

private:
    void watchCatalogue(const std::shared_ptr<RenderCatalogue>& catalogue);
    void onProjectClosed();
    void onEntryEdited(const QString& entryId);
    void onEntryRemoved(const QString& entryId);
    void retargetSnapshotReaders();
    void materializeImage(const std::shared_ptr<RenderCatalogue>& catalogue, const std::string& entryId, const std::string& member);
    void onImageMaterialized(const std::shared_ptr<RenderCatalogue>& catalogue, const std::string& entryId, bool ok);
    void enqueue(const std::shared_ptr<Job>& job, const std::function<void()>& work);
    void drain(const std::shared_ptr<Job>& job);
    void onFrameWritten(const std::shared_ptr<Job>& job, int frame, double progress);
    void onRenderEnded(const std::shared_ptr<Job>& job, bool stopped, bool failed);
    void captureWrittenFrame(const std::shared_ptr<Job>& job, int frame);
    void finishJob(const std::shared_ptr<Job>& job, bool stopped, bool failed);
    void retire(const std::string& entryId);

    AppInstance* _app;
    mutable std::mutex _mutex;
    std::condition_variable _idle;
    std::shared_ptr<RenderCatalogue> _catalogue;
    bool _enabled;
    std::map<std::string, std::shared_ptr<Job>> _jobs;
    // Main thread only.
    std::map<std::string, NodePtr> _snapshotReaders;
    // Entries whose image is being copied out of the project file. Main thread only.
    std::set<std::string> _materializing;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RenderCatalogueJobs_h
