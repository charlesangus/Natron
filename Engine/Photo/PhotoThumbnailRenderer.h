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

#ifndef Engine_Photo_PhotoThumbnailRenderer_h
#define Engine_Photo_PhotoThumbnailRenderer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QtCore/QByteArray>
#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>

#include "Engine/EngineFwd.h"
#include "Engine/Photo/PhotoCatalog.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Renders the take of a catalog image through its graph in a hidden NatronRenderer child
 * process and keeps the result in the catalog's thumbnail table.
 *
 * A request names an image and a take (kDefaultTake: the image's main take, else its first). The
 * renderer reads the take's latest project file, derives the cache key "viewedTake:<sha1 of the file>"
 * and, when the catalog holds a thumbnail stored under that key, answers from it. Otherwise it
 * sends the file to the child, which loads it into a scratch app instance and renders the
 * thumbnail output (the RenderOutput whose purpose is "thumbnail", else the first RenderOutput by
 * name, else the input of the first Viewer) once at kLongEdge, and stores the JPEG under the
 * take. A take that cannot be rendered is reported once per file content; it is retried when the
 * file changes.
 *
 * Nothing runs while nothing is queued: the child is started by the first take that needs a
 * render and ends after an idle timeout, when the catalog changes, or with the renderer. A child
 * that dies mid-render is replaced and the take tried once more; a second death fails the take
 * for its file content. After kMaxStartFailures children in a row die or fail before taking a
 * job, no child is started and requests fail until kStartRetryMs has passed or the catalog
 * changes. A request for the take being worked on is served again once that work ends, so a take
 * re-saved meanwhile is not left with the thumbnail of its previous content.
 *
 * Everything here runs on the owner's thread, the GUI thread. Its catalog calls preempt reads that
 * other threads make under a PhotoCatalog::PreemptibleReads, such as the Library's listing load,
 * and are refused while another holder (an import, a Library job, an edit queued through
 * PhotoCatalog::runQueuedWrite) has the catalog. It only ever does a few lookups per event-loop
 * turn, and none at all while holdCatalog() is on. Hashing a take file runs on a
 * pool thread, and the result is remembered per file, size and modification time. A catalog that
 * is busy (an import holds it) defers the request or the store. Renders wait while a viewer of
 * any open project is rendering; a child already working on a take is stopped (SIGSTOP) until the
 * viewer is done, and the time it spends stopped does not count against its time limit.
 *
 * The child runs at the lowest CPU and I/O priority and is killed when its parent ends, however it
 * ends, and when the application quits.
 *
 * Background requests fill in thumbnails nobody is looking at. They wait in their own queue,
 * oldest first, and one is served only when no visible request waits. The child renders a
 * background job on one thread and a visible one on workerRenderThreads(). A
 * visible request that arrives during a background render lets it run for the preempt grace
 * period, so the short jobs that make up most of a fill are not thrown away, then, once no viewer
 * is rendering, asks the child to cancel it and puts the background request at the back of its
 * queue, so the rest of the fill goes on while the user browses. The same child then takes the
 * visible request, without a new start. A background job the child finished or failed before the
 * cancel reached it is delivered or reported as it would have been without the cancel. A child that does not answer the cancel
 * within kCancelTimeoutMs is killed, which does not count as a death. A background request
 * preempted kMaxPreemptions times is left to finish, and visible requests wait for it, so a long
 * take is not thrown away over and over.
 * Turning background work off or clearing it drops the background queue and kills the child when
 * it is rendering a background request, without reporting a failure.
 **/
class PhotoThumbnailRenderer : public QObject {
    Q_OBJECT

public:
    static constexpr int kLongEdge = PhotoCatalog::kTakeThumbnailLongEdge;
    static constexpr std::int64_t kDefaultTake = -1;
    static constexpr int kDefaultIdleTimeoutMs = 20000;
    static constexpr int kMaxStartFailures = 3;
    static constexpr int kStartRetryMs = 60000;
    static constexpr int kDefaultPreemptGraceMs = 1000;
    static constexpr int kMaxPreemptions = 2;
    static constexpr int kCancelTimeoutMs = 3000;

    explicit PhotoThumbnailRenderer(QObject* parent = nullptr);
    ~PhotoThumbnailRenderer() override;

    /// Switches to another catalog (or none): ends the child, forgets the queue and recorded
    /// errors. The catalog must outlive the renderer or be detached first.
    void setCatalog(PhotoCatalog* catalog);

    /// Queues a request; one already queued or running for the same image and take is kept.
    /// Newest requests are served first.
    void request(std::int64_t imageId, std::int64_t takeId);

    /// Queues a background request, served oldest first and only while no visible request waits.
    /// Dropped when the same image and take is already queued, deferred or being worked on, and
    /// ignored while background work is off. A later request() for it makes it visible.
    void requestBackground(std::int64_t imageId, std::int64_t takeId);

    /// On by default. Turning it off clears the background work, as clearBackground() does.
    void setBackgroundEnabled(bool enabled);
    bool backgroundEnabled() const { return _backgroundEnabled; }

    /// Forgets every background request and ends a background render under way. Nothing is
    /// reported for the requests dropped.
    void clearBackground();

    /// Forgets every request, visible and background, and kills the child at once, whatever it is
    /// doing. Nothing is reported for the requests dropped; renders already finished are still
    /// stored. A later request starts a new child.
    void cancelAll();

    /// Requests waiting, set aside or being worked on, visible and background alike.
    int pendingCount() const;

    /// Background requests waiting, including those set aside while a viewer renders.
    int backgroundQueued() const;

    /// Whether a background request is being worked on.
    bool backgroundActive() const { return _stage != eIdle && _activeRequest.background; }

    /// While held, the renderer makes no catalog call: requests wait in the queue and finished
    /// renders wait to be stored, so a worker's preemptible read (the Library's listing load) is
    /// not interrupted by them. Releasing serves the queue again.
    void holdCatalog(bool held);
    bool catalogHeld() const { return _catalogHeld; }

    /// Replaces the check that holds renders back while the user's viewer is rendering.
    void setBusyCheck(std::function<bool()> check);

    /// How long a background render may go on once a visible request waits behind it.
    void setPreemptGraceMs(int ms) { _preemptGraceMs = ms; }

    /// How long the child lives with an empty queue before it ends.
    void setIdleTimeoutMs(int ms) { _idleMs = ms; }

    /// The NatronRenderer to start; by default the one beside the running executable or in the
    /// build tree's Renderer folder.
    void setWorkerExecutable(const QString& path) { _executable = path; }

    /// Arguments added after the production ones; for starting a child that fails.
    void setExtraWorkerArguments(const QStringList& arguments) { _extraArguments = arguments; }

    /// The NatronRenderer beside the running executable or in the build tree's Renderer folder;
    /// empty when there is none.
    static QString locateWorkerExecutable();

    /// The child's command line after its program: the worker switch with the name of the local
    /// server it connects to, and the settings it runs with. Every setting named here must exist.
    static QStringList workerArguments(const QString& serverName, int renderThreads);

    /// The RAM the child's image cache may hold. A thumbnail renders one image at kLongEdge, so the
    /// cache only serves reuse within that one render, and a budget sized off the machine's RAM
    /// would only take memory from the user's session.
    static constexpr std::uint64_t kWorkerCacheBytes = 256ULL * 1024ULL * 1024ULL;

    /// The most render threads the child is given, however many the machine has.
    static constexpr int kMaxWorkerRenderThreads = 4;

    /// The maxRAMPercent the child runs with on a machine with totalRam bytes: kWorkerCacheBytes
    /// rounded down to a whole percent, at least 1 since the setting takes whole percents only. It
    /// sizes the child's other RAM budgets; the child sets its image cache to kWorkerCacheBytes
    /// itself, since 1% of a large machine is far more.
    static int workerRamPercent(std::uint64_t totalRam);

    /// Render threads of the child and of a visible job: a quarter of the machine's threads, at
    /// least one and at most kMaxWorkerRenderThreads, so the child leaves the rest to the user's
    /// own work.
    static int workerRenderThreads();

    /// The child's environment: base with the disk cache tier and the GPU off, and OpenMP's and
    /// OpenImageIO's thread counts set to workerRenderThreads().
    static QProcessEnvironment workerEnvironment(const QProcessEnvironment& base);

    /// The cache key of a take file, "viewedTake:" followed by the SHA-1 of its content. False, with
    /// *error set, when the file cannot be read.
    /// A cancel that turns true stops the read between chunks, with *error set.
    static bool sourceKeyOfFile(const std::string& file, std::string* key, std::string* error, const std::atomic<bool>* cancel = nullptr);

    /// Renders that finished with an image.
    int renderCount() const { return _renderCount; }

    /// Whether a child process, running or starting, exists.
    bool workerRunning() const { return _worker != nullptr; }

    /// How many children were started.
    int workerStartCount() const { return _workerStarts; }

    /// How many render jobs were sent to a child.
    int jobsSent() const { return _jobsSent; }

    /// The render thread count sent with the latest job, 0 before the first.
    int lastJobThreads() const { return _lastJobThreads; }

    /// The render thread count the child reported having in effect for the latest job it
    /// finished with an image, 0 before the first.
    int lastWorkerThreads() const { return _lastWorkerThreads; }

    /// The process id of the current child, 0 when there is none.
    qint64 workerPid() const;

    /// Whether the child has the active request's job, is starting to take it, or is cancelling it.
    bool jobRendering() const { return _stage == eWaitingForWorker || _stage == eRendering || _stage == eCancelling; }

    /// Whether the child is stopped while a viewer renders.
    bool workerStopped() const { return _workerStopped; }

Q_SIGNALS:
    /// A child was started or ended: workerRunning() changed.
    void workerChanged();

    /// jobRendering() or workerStopped() changed. Emitted from inside the renderer's own calls, so
    /// a receiver must not call back into it other than to read its state.
    void jobStateChanged();

    /// A rendered thumbnail, from the catalog or just rendered. requestedTakeId is the take as
    /// requested, takeId the take it was made from.
    void thumbnailReady(qlonglong imageId, qlonglong requestedTakeId, qlonglong takeId, const QByteArray& jpeg);

    /// The take cannot be rendered; the embedded thumbnail stays. retryable is true when the
    /// thumbnail renderer could not be started, which a request made after kStartRetryMs may
    /// overcome; otherwise the take's current content is what failed.
    void thumbnailFailed(qlonglong imageId, qlonglong requestedTakeId, const QString& error, bool retryable);

private:
    enum Stage {
        eIdle,
        eHashing,
        eWaitingForWorker,
        eRendering,
        eCancelling
    };

    struct Request {
        std::int64_t imageId = 0;
        std::int64_t takeId = kDefaultTake;
        int workerDeaths = 0;
        int preemptions = 0;
        bool background = false;
    };

    struct Resolved {
        std::int64_t takeId = 0;
        std::string file;
        std::string key;
    };

    struct KnownError {
        std::string key;
        std::string message;
    };

    struct KeyEntry {
        std::int64_t mtime = 0;
        std::int64_t size = 0;
        std::string key;
    };

    struct PendingStore {
        std::int64_t imageId = 0;
        std::int64_t takeId = 0;
        std::string key;
        std::string jpeg;
    };

    struct Worker;

    void setStage(Stage stage);
    void pump();
    void schedulePump(int delayMs);
    bool serveNext();
    bool hasBackground() const { return !_backgroundPending.empty(); }
    bool takeBackground(Request* out);
    void cancelActiveBackground();
    void preemptBackground();
    void onPreempt();
    void onCancelTimeout();
    bool proceed();
    std::string locate(const Request& request, Resolved* out);
    void onKeyComputed(std::uint64_t generation, const std::string& file, std::int64_t mtime, std::int64_t size, const std::string& key, const std::string& error);
    void requeue(const Request& request);
    void retry(const Request& request, int delayMs, bool toBack = false);
    void defer();
    void noteStartFailure();
    bool startsSuspended();
    void deliver(const Resolved& resolved, const std::string& jpeg);
    void failActive(const std::string& message, bool remember, bool retryable = false);
    void finishActive();
    void flushStores();

    bool dispatch();
    QString resolveExecutable() const;
    bool startWorker();
    void retireWorker(bool kill);
    void sendJob();
    void onWorkerConnection(std::uint64_t serial);
    void onWorkerData(std::uint64_t serial);
    void onWorkerGone(std::uint64_t serial, const QString& reason);
    void onJobResult(bool ok, const std::string& message);
    void onIdle();
    void onWatchdog();
    void watchJob();
    void unwatchJob();
    void onViewerCheck();
    void continueWorker();

    PhotoCatalog* _catalog = nullptr;
    std::uint64_t _generation = 0;
    std::shared_ptr<std::atomic<bool>> _hashCancel = std::make_shared<std::atomic<bool>>(false);
    std::deque<Request> _queue;
    std::set<std::pair<std::int64_t, std::int64_t>> _queued;
    // Entries whose pair has left _backgroundPending were made visible or dropped and are skipped.
    std::deque<Request> _backgroundQueue;
    std::set<std::pair<std::int64_t, std::int64_t>> _backgroundPending;
    bool _backgroundEnabled = true;
    Stage _stage = eIdle;
    Request _activeRequest;
    bool _activeRequestedAgain = false;
    std::vector<Request> _deferred;
    Resolved _activeResolved;
    std::map<std::int64_t, KnownError> _errors;
    std::map<std::string, KeyEntry> _keys;
    std::vector<PendingStore> _pendingStores;
    std::function<bool()> _busyCheck;
    bool _catalogHeld = false;
    QTimer _pumpTimer;
    QTimer _idleTimer;
    QTimer _watchdogTimer;
    QTimer _viewerTimer;
    QTimer _preemptTimer;
    QTimer _cancelTimer;
    int _preemptGraceMs = kDefaultPreemptGraceMs;
    bool _workerStopped = false;
    int _watchdogRemainingMs = 0;
    int _idleMs = kDefaultIdleTimeoutMs;
    QString _executable;
    QStringList _extraArguments;
    QString _lastStartError;

    std::unique_ptr<Worker> _worker;
    std::unique_ptr<QTemporaryDir> _outputDir;
    std::uint64_t _workerSerial = 0;
    std::uint64_t _jobId = 0;
    std::string _jobOutput;
    int _workerStarts = 0;
    int _jobsSent = 0;
    int _lastJobThreads = 0;
    int _lastWorkerThreads = 0;
    int _startFailures = 0;
    QElapsedTimer _startFailureClock;
    int _renderCount = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoThumbnailRenderer_h
