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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "PhotoThumbnailRenderer.h"

#include <algorithm>
#include <vector>

#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDebug>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QMetaObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QProcessEnvironment>
#include <QtCore/QRunnable>
#include <QtCore/QStringList>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>
#include <QtCore/QUrl>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/PhotoThumbnailWorker.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

struct PhotoThumbnailRenderer::Worker {
    std::uint64_t serial = 0;
    QProcess* process = nullptr;
    QLocalServer* server = nullptr;
    QLocalSocket* socket = nullptr;
    QByteArray input;
    QByteArray errorPending;
    QStringList errorLines;

    void drainErrors()
    {
        if (!process) {
            return;
        }
        errorPending += process->readAllStandardError();
        int newline;
        while ((newline = errorPending.indexOf('\n')) >= 0) {
            addErrorLine(errorPending.left(newline));
            errorPending.remove(0, newline + 1);
        }
        if (errorPending.size() > kMaxErrorLineBytes) {
            addErrorLine(errorPending);
            errorPending.clear();
        }
    }

    // Text still waiting for its newline when the child ended is part of what it said.
    QString errorText()
    {
        drainErrors();
        if (!errorPending.isEmpty()) {
            addErrorLine(errorPending);
            errorPending.clear();
        }

        return errorLines.join(QLatin1Char('\n'));
    }

private:
    static constexpr int kMaxErrorLines = 20;
    static constexpr int kMaxErrorLineBytes = 400;

    void addErrorLine(const QByteArray& raw)
    {
        const QString line = QString::fromUtf8(raw.left(kMaxErrorLineBytes)).trimmed();
        if (line.isEmpty()) {
            return;
        }
        errorLines.push_back(line);
        while (errorLines.size() > kMaxErrorLines) {
            errorLines.pop_front();
        }
    }
};

namespace {
constexpr int kMaxQueued = 512;
constexpr int kMaxKeys = 4096;
constexpr int kMaxPendingStores = 64;
constexpr int kPumpBudgetMs = 6;
constexpr int kBusyRetryMs = 1000;
constexpr int kViewerRetryMs = 250;
constexpr int kDestructorWaitMs = 100;
constexpr qint64 kHashChunkBytes = 1024 * 1024;
constexpr int kJobTimeoutMs = 5 * 60 * 1000;
constexpr int kReapMs = 5000;
constexpr int kWorkerNice = 19;
constexpr int kIoprioWhoProcess = 1;
constexpr int kIoprioClassIdle = 3;
constexpr int kIoprioClassShift = 13;

// Runs in the child between vfork and exec, sharing the parent's memory, so it makes
// async-signal-safe system calls only and writes no variable. Priorities set here, before exec, are
// inherited by every thread the child starts. The death signal follows the thread that forked,
// which is the GUI thread and lasts as long as the parent.
void
prepareWorkerChild(pid_t parent)
{
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    // A parent that died before the death signal was armed sends none.
    if (::getppid() != parent) {
        ::_exit(1);
    }
    ::setpriority(PRIO_PROCESS, 0, kWorkerNice);
    ::syscall(SYS_ioprio_set, kIoprioWhoProcess, 0, kIoprioClassIdle << kIoprioClassShift);
}

// Renders size themselves by the global pool, so hashing a take file there would take one of their threads.
QThreadPool*
hashPool()
{
    // Never deleted: deleting a pool waits for its tasks, and a hash may still be reading at exit.
    static QThreadPool* const pool = []() {
        QThreadPool* created = new QThreadPool;
        created->setMaxThreadCount(1);

        return created;
    }();

    return pool;
}

bool
anyViewerRendering()
{
    if (!appPTR) {
        return false;
    }
    const AppInstanceVec& apps = appPTR->getAppInstances();
    for (const AppInstancePtr& app : apps) {
        if (!app || !app->getProject()) {
            continue;
        }
        NodesList nodes;
        app->getProject()->getNodes_recursive(nodes, true);
        for (const NodePtr& node : nodes) {
            if (node && node->isEffectViewer() && node->isNodeRendering()) {
                return true;
            }
        }
    }

    return false;
}

QByteArray
encode(const std::string& text)
{
    return QUrl::toPercentEncoding(QString::fromStdString(text));
}

std::string
decode(const QByteArray& text)
{
    return QUrl::fromPercentEncoding(text).toStdString();
}

std::int64_t
fileSize(const std::string& file)
{
    return QFileInfo(QString::fromStdString(file)).size();
}
} // namespace

PhotoThumbnailRenderer::PhotoThumbnailRenderer(QObject* parent)
    : QObject(parent)
    , _busyCheck(anyViewerRendering)
{
    _pumpTimer.setSingleShot(true);
    _idleTimer.setSingleShot(true);
    _watchdogTimer.setSingleShot(true);
    _preemptTimer.setSingleShot(true);
    _cancelTimer.setSingleShot(true);
    _viewerTimer.setInterval(kViewerRetryMs);
    connect(&_pumpTimer, &QTimer::timeout, this, [this]() { pump(); });
    connect(&_idleTimer, &QTimer::timeout, this, [this]() { onIdle(); });
    connect(&_watchdogTimer, &QTimer::timeout, this, [this]() { onWatchdog(); });
    connect(&_viewerTimer, &QTimer::timeout, this, [this]() { onViewerCheck(); });
    connect(&_preemptTimer, &QTimer::timeout, this, [this]() { onPreempt(); });
    connect(&_cancelTimer, &QTimer::timeout, this, [this]() { onCancelTimeout(); });
    // An owner may never be destroyed on the way out, and its child would outlive the session.
    if (QCoreApplication* application = QCoreApplication::instance()) {
        connect(application, &QCoreApplication::aboutToQuit, this, [this]() { cancelAll(); });
    }
}

PhotoThumbnailRenderer::~PhotoThumbnailRenderer()
{
    // An owner holding the renderer as a member would be called back with its other members gone.
    blockSignals(true);
    _hashCancel->store(true);
    if (_worker) {
        QProcess* process = _worker->process;
        retireWorker(true);
        // SIGKILL ends the throwaway child at once; the short wait only reaps it, so the GUI thread is not held.
        if (process) {
            process->waitForFinished(kDestructorWaitMs);
        }
    }
}

void
PhotoThumbnailRenderer::setCatalog(PhotoCatalog* catalog)
{
    ++_generation;
    _hashCancel->store(true);
    _hashCancel = std::make_shared<std::atomic<bool>>(false);
    _catalog = catalog;
    _queue.clear();
    _queued.clear();
    _backgroundQueue.clear();
    _backgroundPending.clear();
    _deferred.clear();
    _activeRequestedAgain = false;
    _errors.clear();
    _pendingStores.clear();
    _startFailures = 0;
    _startFailureClock.invalidate();
    setStage(eIdle);
    _pumpTimer.stop();
    _idleTimer.stop();
    unwatchJob();
    retireWorker(true);
}

void
PhotoThumbnailRenderer::holdCatalog(bool held)
{
    if (held == _catalogHeld) {
        return;
    }
    _catalogHeld = held;
    if (!held) {
        schedulePump(0);
    }
}

void
PhotoThumbnailRenderer::setBusyCheck(std::function<bool()> check)
{
    _busyCheck = check ? std::move(check) : std::function<bool()>(anyViewerRendering);
}

void
PhotoThumbnailRenderer::request(std::int64_t imageId, std::int64_t takeId)
{
    if (!_catalog) {
        return;
    }
    if (_stage != eIdle && _activeRequest.imageId == imageId && _activeRequest.takeId == takeId) {
        _activeRequest.background = false;
        _activeRequestedAgain = true;

        return;
    }
    const std::pair<std::int64_t, std::int64_t> key(imageId, takeId);
    if (!_queued.insert(key).second && _backgroundPending.erase(key) == 0) {
        for (Request& deferred : _deferred) {
            if (deferred.imageId == imageId && deferred.takeId == takeId) {
                deferred.background = false;
            }
        }

        return;
    }
    Request r;
    r.imageId = imageId;
    r.takeId = takeId;
    _queue.push_back(r);
    if (static_cast<int>(_queue.size()) > kMaxQueued) {
        _queued.erase(std::make_pair(_queue.front().imageId, _queue.front().takeId));
        _queue.pop_front();
    }
    if (_stage == eIdle) {
        schedulePump(0);
    } else if (_activeRequest.background) {
        preemptBackground();
    }
}

void
PhotoThumbnailRenderer::requestBackground(std::int64_t imageId, std::int64_t takeId)
{
    if (!_catalog || !_backgroundEnabled) {
        return;
    }
    if (_stage != eIdle && _activeRequest.imageId == imageId && _activeRequest.takeId == takeId) {
        return;
    }
    const std::pair<std::int64_t, std::int64_t> key(imageId, takeId);
    if (!_queued.insert(key).second) {
        return;
    }
    Request r;
    r.imageId = imageId;
    r.takeId = takeId;
    r.background = true;
    _backgroundQueue.push_back(r);
    _backgroundPending.insert(key);
    if (_stage == eIdle) {
        schedulePump(0);
    }
}

void
PhotoThumbnailRenderer::setBackgroundEnabled(bool enabled)
{
    _backgroundEnabled = enabled;
    if (!enabled) {
        clearBackground();
    }
}

void
PhotoThumbnailRenderer::clearBackground()
{
    for (const std::pair<std::int64_t, std::int64_t>& key : _backgroundPending) {
        _queued.erase(key);
    }
    _backgroundPending.clear();
    _backgroundQueue.clear();
    std::vector<Request> kept;
    for (const Request& deferred : _deferred) {
        if (deferred.background) {
            _queued.erase(std::make_pair(deferred.imageId, deferred.takeId));
        } else {
            kept.push_back(deferred);
        }
    }
    _deferred.swap(kept);
    if (_stage != eIdle && _activeRequest.background) {
        cancelActiveBackground();
    }
}

void
PhotoThumbnailRenderer::cancelAll()
{
    ++_generation;
    _hashCancel->store(true);
    _hashCancel = std::make_shared<std::atomic<bool>>(false);
    _queue.clear();
    _queued.clear();
    _backgroundQueue.clear();
    _backgroundPending.clear();
    _deferred.clear();
    _activeRequestedAgain = false;
    setStage(eIdle);
    _pumpTimer.stop();
    _idleTimer.stop();
    unwatchJob();
    retireWorker(true);
    if (!_pendingStores.empty()) {
        schedulePump(kBusyRetryMs);
    }
}

int
PhotoThumbnailRenderer::pendingCount() const
{
    return static_cast<int>(_queue.size() + _backgroundPending.size() + _deferred.size()) + (_stage != eIdle ? 1 : 0);
}

int
PhotoThumbnailRenderer::backgroundQueued() const
{
    int count = static_cast<int>(_backgroundPending.size());
    for (const Request& deferred : _deferred) {
        if (deferred.background) {
            ++count;
        }
    }

    return count;
}

// Ends the active background request without reporting it. A child working on it is killed rather
// than left to finish, so turning background work off frees the machine at once.
void
PhotoThumbnailRenderer::cancelActiveBackground()
{
    _activeRequestedAgain = false;
    if (_stage == eWaitingForWorker || _stage == eRendering || _stage == eCancelling) {
        continueWorker();
        retireWorker(true);
    }
    finishActive();
}

// A child still starting has not taken the job, so the background request steps aside at once.
void
PhotoThumbnailRenderer::preemptBackground()
{
    if (_stage == eWaitingForWorker) {
        retry(_activeRequest, 0);
    } else if (_stage == eRendering && _activeRequest.preemptions < kMaxPreemptions && !_preemptTimer.isActive()) {
        _preemptTimer.start(_preemptGraceMs);
    }
}

void
PhotoThumbnailRenderer::onPreempt()
{
    if (_stage != eRendering || !_activeRequest.background || _queue.empty() || !_worker || !_worker->socket) {
        return;
    }
    // The visible request waits for the viewer anyway, so cancelling now would only wake the child
    // to compete with the viewer and throw its progress away.
    if (_workerStopped || (_busyCheck && _busyCheck())) {
        _preemptTimer.start(kViewerRetryMs);

        return;
    }
    ++_activeRequest.preemptions;
    // A stopped child cannot read the cancel, let alone answer it.
    continueWorker();
    _worker->socket->write("CANCEL\t" + QByteArray::number(static_cast<qulonglong>(_jobId)) + "\n");
    setStage(eCancelling);
    _cancelTimer.start(kCancelTimeoutMs);
}

void
PhotoThumbnailRenderer::onCancelTimeout()
{
    if (_stage != eCancelling) {
        return;
    }
    retireWorker(true);
    retry(_activeRequest, 0, true);
}

bool
PhotoThumbnailRenderer::takeBackground(Request* out)
{
    if (_backgroundPending.empty()) {
        _backgroundQueue.clear();

        return false;
    }
    while (!_backgroundQueue.empty()) {
        const Request r = _backgroundQueue.front();
        _backgroundQueue.pop_front();
        if (_backgroundPending.erase(std::make_pair(r.imageId, r.takeId)) != 0) {
            *out = r;

            return true;
        }
    }

    return false;
}

bool
PhotoThumbnailRenderer::sourceKeyOfFile(const std::string& file, std::string* key, std::string* error, const std::atomic<bool>* cancel)
{
    QFile f(QString::fromStdString(file));
    if (!f.open(QIODevice::ReadOnly)) {
        *error = "Cannot read " + file;

        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha1);
    while (!f.atEnd()) {
        if (cancel && cancel->load()) {
            *error = "Hashing " + file + " was cancelled";

            return false;
        }
        const QByteArray chunk = f.read(kHashChunkBytes);
        if (chunk.isEmpty() && f.error() != QFileDevice::NoError) {
            *error = "Cannot read " + file;

            return false;
        }
        hash.addData(chunk);
    }
    *key = "viewedTake:" + hash.result().toHex().toStdString();

    return true;
}

void
PhotoThumbnailRenderer::schedulePump(int delayMs)
{
    if (!_pumpTimer.isActive() || _pumpTimer.remainingTime() > delayMs) {
        _pumpTimer.start(delayMs);
    }
}

void
PhotoThumbnailRenderer::requeue(const Request& request)
{
    retry(request, kBusyRetryMs);
}

void
PhotoThumbnailRenderer::retry(const Request& request, int delayMs, bool toBack)
{
    _activeRequestedAgain = false;
    const std::pair<std::int64_t, std::int64_t> key(request.imageId, request.takeId);
    if (_queued.insert(key).second) {
        if (request.background) {
            if (toBack) {
                _backgroundQueue.push_back(request);
            } else {
                _backgroundQueue.push_front(request);
            }
            _backgroundPending.insert(key);
        } else {
            _queue.push_back(request);
        }
    }
    setStage(eIdle);
    unwatchJob();
    schedulePump(delayMs);
}

// Sets the active request aside while a viewer renders, so the requests behind it that the catalog
// answers are still served.
void
PhotoThumbnailRenderer::defer()
{
    _activeRequestedAgain = false;
    if (_queued.insert(std::make_pair(_activeRequest.imageId, _activeRequest.takeId)).second) {
        _deferred.push_back(_activeRequest);
    }
    setStage(eIdle);
    schedulePump(_queue.empty() ? kViewerRetryMs : 0);
}

void
PhotoThumbnailRenderer::noteStartFailure()
{
    ++_startFailures;
    if (_startFailures >= kMaxStartFailures) {
        _startFailureClock.start();
    }
}

bool
PhotoThumbnailRenderer::startsSuspended()
{
    if (_startFailures < kMaxStartFailures) {
        return false;
    }
    if (_startFailureClock.isValid() && _startFailureClock.elapsed() < kStartRetryMs) {
        return true;
    }
    // One more child may try; it failing suspends starts again.
    _startFailures = kMaxStartFailures - 1;
    _startFailureClock.invalidate();

    return false;
}

std::string
PhotoThumbnailRenderer::locate(const Request& request, Resolved* out)
{
    std::vector<PhotoCatalog::TakeRow> takes;
    std::string error = _catalog->takesOfImage(request.imageId, &takes);
    if (!error.empty()) {
        return error;
    }
    const PhotoCatalog::TakeRow* chosen = nullptr;
    if (request.takeId > 0) {
        for (const PhotoCatalog::TakeRow& take : takes) {
            if (take.id == request.takeId) {
                chosen = &take;
                break;
            }
        }
    } else {
        chosen = PhotoCatalog::defaultTake(takes);
    }
    if (!chosen) {
        return "The image has no such take";
    }
    std::string imagePath;
    error = _catalog->imagePath(request.imageId, &imagePath);
    if (!error.empty()) {
        return error;
    }
    if (imagePath.empty()) {
        return "The image is not in the catalog";
    }
    TakeName name;
    if (!catalogTakeName(imagePath, chosen->name, chosen->latestVersion, &name)) {
        return "The take has no project file";
    }
    out->takeId = chosen->id;
    out->file = name.format();

    return std::string();
}

void
PhotoThumbnailRenderer::pump()
{
    if (_catalogHeld) {
        return;
    }
    flushStores();
    if (!_catalog || _stage != eIdle) {
        return;
    }
    if (_queue.empty() && !_deferred.empty()) {
        if (_busyCheck && _busyCheck()) {
            _pumpTimer.start(kViewerRetryMs);

            return;
        }
        // Newest first, as they were set aside; background ones go back ahead of the background queue.
        for (auto it = _deferred.rbegin(); it != _deferred.rend(); ++it) {
            if (it->background) {
                _backgroundQueue.push_front(*it);
                _backgroundPending.insert(std::make_pair(it->imageId, it->takeId));
            } else {
                _queue.push_back(*it);
            }
        }
        _deferred.clear();
    }
    if (_queue.empty() && !hasBackground()) {
        return;
    }

    QElapsedTimer budget;
    budget.start();
    while (_catalog && _stage == eIdle && budget.elapsed() < kPumpBudgetMs) {
        // Background work waits while anything is set aside for a viewer, so it is not set aside too.
        if (_queue.empty() && (!_deferred.empty() || !hasBackground())) {
            break;
        }
        if (!serveNext()) {
            return;
        }
    }
    if (!_catalog || _stage != eIdle) {
        return;
    }
    if (!_queue.empty() || (_deferred.empty() && hasBackground())) {
        schedulePump(0);
    } else if (!_deferred.empty()) {
        // Overrides an immediate pump asked for during the loop, which would only set the same requests aside again.
        _pumpTimer.start(kViewerRetryMs);
    }
}

// False when the catalog is busy and the request went back to the queue for a later turn.
bool
PhotoThumbnailRenderer::serveNext()
{
    Request request;
    if (!_queue.empty()) {
        request = _queue.back();
        _queue.pop_back();
    } else if (!takeBackground(&request)) {
        return true;
    }
    _queued.erase(std::make_pair(request.imageId, request.takeId));
    _activeRequest = request;
    _activeResolved = Resolved();
    setStage(eHashing);

    std::string error = locate(request, &_activeResolved);
    if (error == PhotoCatalog::busyError()) {
        requeue(request);

        return false;
    }
    if (!error.empty()) {
        failActive(error, false);

        return true;
    }

    const std::int64_t mtime = PhotoCatalog::modificationTime(_activeResolved.file);
    if (mtime == 0) {
        failActive("Cannot read " + _activeResolved.file, false);

        return true;
    }
    const std::int64_t size = fileSize(_activeResolved.file);
    const auto known = _keys.find(_activeResolved.file);
    if (known != _keys.end() && known->second.mtime == mtime && known->second.size == size) {
        _activeResolved.key = known->second.key;

        return proceed();
    }

    const std::uint64_t generation = _generation;
    const std::string file = _activeResolved.file;
    const std::shared_ptr<std::atomic<bool>> cancel = _hashCancel;
    QPointer<PhotoThumbnailRenderer> self(this);
    hashPool()->start(QRunnable::create([self, generation, file, mtime, size, cancel]() {
        std::string key;
        std::string hashError;
        if (!sourceKeyOfFile(file, &key, &hashError, cancel.get())) {
            key.clear();
        }
        // The renderer may be deleted at any moment on the GUI thread, so the pointer is only
        // tested there, from the application object, which outlives it.
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, generation, file, mtime, size, key, hashError]() {
            if (self) {
                self->onKeyComputed(generation, file, mtime, size, key, hashError);
            } }, Qt::QueuedConnection);
    }));

    return true;
}

void
PhotoThumbnailRenderer::onKeyComputed(std::uint64_t generation, const std::string& file, std::int64_t mtime, std::int64_t size, const std::string& key, const std::string& error)
{
    if (generation != _generation || _stage != eHashing || file != _activeResolved.file) {
        return;
    }
    if (key.empty()) {
        failActive(error.empty() ? "Cannot read " + file : error, false);

        return;
    }
    if (static_cast<int>(_keys.size()) >= kMaxKeys) {
        _keys.clear();
    }
    KeyEntry entry;
    entry.mtime = mtime;
    entry.size = size;
    entry.key = key;
    _keys[file] = entry;
    _activeResolved.key = key;
    proceed();
}

// The active request has its file and key. False when the catalog is busy and the request was requeued.
bool
PhotoThumbnailRenderer::proceed()
{
    for (const PendingStore& pending : _pendingStores) {
        if (pending.takeId == _activeResolved.takeId && pending.key == _activeResolved.key) {
            deliver(_activeResolved, pending.jpeg);

            return true;
        }
    }

    const auto knownError = _errors.find(_activeResolved.takeId);
    if (knownError != _errors.end() && knownError->second.key == _activeResolved.key) {
        failActive(knownError->second.message, false);

        return true;
    }

    if (_catalogHeld) {
        requeue(_activeRequest);

        return false;
    }
    PhotoCatalog::ThumbnailData stored;
    bool found = false;
    const std::string error = _catalog->thumbnail(_activeRequest.imageId, _activeResolved.takeId, kLongEdge, &stored, &found);
    if (error == PhotoCatalog::busyError()) {
        requeue(_activeRequest);

        return false;
    }
    if (error.empty() && found && stored.sourceKey == _activeResolved.key) {
        deliver(_activeResolved, stored.bytes);

        return true;
    }

    return dispatch();
}

void
PhotoThumbnailRenderer::deliver(const Resolved& resolved, const std::string& jpeg)
{
    const Request request = _activeRequest;
    finishActive();
    Q_EMIT thumbnailReady(request.imageId, request.takeId, resolved.takeId, QByteArray(jpeg.data(), static_cast<int>(jpeg.size())));
}

void
PhotoThumbnailRenderer::failActive(const std::string& message, bool remember, bool retryable)
{
    const Request request = _activeRequest;
    if (remember) {
        _errors[_activeResolved.takeId] = KnownError { _activeResolved.key, message };
    }
    finishActive();
    Q_EMIT thumbnailFailed(request.imageId, request.takeId, QString::fromStdString(message), retryable);
}

void
PhotoThumbnailRenderer::finishActive()
{
    setStage(eIdle);
    unwatchJob();
    if (_activeRequestedAgain) {
        _activeRequestedAgain = false;
        Request again = _activeRequest;
        again.workerDeaths = 0;
        if (_queued.insert(std::make_pair(again.imageId, again.takeId)).second) {
            _queue.push_back(again);
        }
    }
    if (!_queue.empty()) {
        schedulePump(0);
    } else if (!_deferred.empty()) {
        schedulePump(kViewerRetryMs);
    } else if (hasBackground()) {
        schedulePump(0);
    } else if (_worker) {
        _idleTimer.start(_idleMs);
    }
}

void
PhotoThumbnailRenderer::flushStores()
{
    if (_pendingStores.empty() || !_catalog) {
        return;
    }
    std::vector<PendingStore> remaining;
    for (PendingStore& pending : _pendingStores) {
        const std::string error = _catalog->storeThumbnail(pending.imageId, pending.takeId, kLongEdge, pending.key, pending.jpeg);
        if (error == PhotoCatalog::busyError()) {
            remaining.push_back(std::move(pending));
        } else if (!error.empty()) {
            qWarning().noquote() << QString::fromStdString("Cannot store a thumbnail: " + error);
        }
    }
    _pendingStores.swap(remaining);
    if (!_pendingStores.empty()) {
        schedulePump(kBusyRetryMs);
    }
}

QString
PhotoThumbnailRenderer::resolveExecutable() const
{
    if (!_executable.isEmpty()) {
        return _executable;
    }

    return locateWorkerExecutable();
}

QStringList
PhotoThumbnailRenderer::workerArguments(const QString& serverName, int renderThreads)
{
    QStringList arguments;
    arguments << QStringLiteral("--") + QString::fromUtf8(kPhotoThumbnailWorkerSwitch) << serverName
              << QStringLiteral("--setting") << QStringLiteral("renderThreads=%1").arg(renderThreads)
              << QStringLiteral("--setting") << QStringLiteral("maxRAMPercent=%1").arg(workerRamPercent(getSystemTotalRAM()))
              << QStringLiteral("--setting") << QStringLiteral("GPUComputeMode=\"off\"");

    return arguments;
}

int
PhotoThumbnailRenderer::workerRamPercent(std::uint64_t totalRam)
{
    if (totalRam == 0) {
        return 1;
    }
    const std::uint64_t percent = kWorkerCacheBytes * 100ULL / totalRam;

    return static_cast<int>(std::max<std::uint64_t>(1, std::min<std::uint64_t>(100, percent)));
}

int
PhotoThumbnailRenderer::workerRenderThreads()
{
    return std::max(1, std::min(kMaxWorkerRenderThreads, QThread::idealThreadCount() / 4));
}

QProcessEnvironment
PhotoThumbnailRenderer::workerEnvironment(const QProcessEnvironment& base)
{
    QProcessEnvironment environment = base;
    environment.insert(QStringLiteral("NATRON_CACHE_DISK_TIER"), QStringLiteral("off"));
    // The GPU --setting is applied after the GPU context has started probing devices; the
    // environment is read before it.
    environment.insert(QStringLiteral("NATRON_GPU"), QStringLiteral("off"));
    // Libraries with pools of their own size them off the machine when these are unset.
    const QString threads = QString::number(workerRenderThreads());
    environment.insert(QStringLiteral("OMP_NUM_THREADS"), threads);
    environment.insert(QStringLiteral("OPENIMAGEIO_THREADS"), threads);

    return environment;
}

QString
PhotoThumbnailRenderer::locateWorkerExecutable()
{
    const QString dir = QCoreApplication::applicationDirPath();
    const QStringList candidates = { dir + QStringLiteral("/NatronRenderer"), dir + QStringLiteral("/../Renderer/NatronRenderer") };
    for (const QString& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable()) {
            return info.absoluteFilePath();
        }
    }

    return QString();
}

bool
PhotoThumbnailRenderer::startWorker()
{
    const QString executable = resolveExecutable();
    if (executable.isEmpty()) {
        noteStartFailure();

        return false;
    }

    std::unique_ptr<Worker> worker(new Worker);
    worker->serial = ++_workerSerial;
    worker->server = new QLocalServer(this);
    worker->server->setSocketOptions(QLocalServer::UserAccessOption);
    const QString serverName = QStringLiteral("natron-photo-thumbnails-%1-%2").arg(QCoreApplication::applicationPid()).arg(worker->serial);
    QLocalServer::removeServer(serverName);
    if (!worker->server->listen(serverName)) {
        delete worker->server;
        noteStartFailure();

        return false;
    }
    const std::uint64_t serial = worker->serial;
    connect(worker->server, &QLocalServer::newConnection, this, [this, serial]() { onWorkerConnection(serial); });

    QStringList arguments;
    arguments << workerArguments(serverName, workerRenderThreads()) << _extraArguments;

    worker->process = new QProcess(this);
    worker->process->setProcessEnvironment(workerEnvironment(QProcessEnvironment::systemEnvironment()));
    worker->process->setStandardOutputFile(QProcess::nullDevice());
    const pid_t parent = ::getpid();
    worker->process->setChildProcessModifier([parent]() { prepareWorkerChild(parent); });
    // With a modifier set, Qt otherwise starts the child with a full fork(), which copies the page
    // tables of this whole process on the GUI thread; a child restarted to preempt a background job
    // while the user scrolls then stalls the grid.
    worker->process->setUnixProcessParameters(QProcess::UnixProcessFlag::UseVFork);
    Worker* rawWorker = worker.get();
    connect(worker->process, &QProcess::readyReadStandardError, this, [rawWorker]() { rawWorker->drainErrors(); });
    connect(worker->process, &QProcess::finished, this, [this, serial](int, QProcess::ExitStatus) {
        onWorkerGone(serial, QStringLiteral("The thumbnail renderer stopped while rendering this take"));
    });
    connect(worker->process, &QProcess::errorOccurred, this, [this, serial](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            onWorkerGone(serial, QStringLiteral("Cannot start the thumbnail renderer"));
        }
    });
    _worker = std::move(worker);
    ++_workerStarts;
    Q_EMIT workerChanged();
    // A program that cannot start reports it from inside start(), which retires the worker.
    _worker->process->start(executable, arguments);

    return _worker != nullptr;
}

void
PhotoThumbnailRenderer::retireWorker(bool kill)
{
    _idleTimer.stop();
    if (!_worker) {
        return;
    }
    continueWorker();
    std::unique_ptr<Worker> worker = std::move(_worker);
    _outputDir.reset();

    QObject::disconnect(worker->server, nullptr, this, nullptr);
    if (worker->socket) {
        QObject::disconnect(worker->socket, nullptr, this, nullptr);
    }
    QObject::disconnect(worker->process, nullptr, this, nullptr);

    // The socket is a child of the server: deleting the server closes it, which is what ends an idle child.
    worker->server->close();
    worker->server->deleteLater();

    QProcess* process = worker->process;
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
        Q_EMIT workerChanged();

        return;
    }
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    connect(process, &QProcess::errorOccurred, process, &QObject::deleteLater);
    if (kill) {
        process->kill();
    } else {
        QPointer<QProcess> guarded(process);
        QTimer::singleShot(kReapMs, process, [guarded]() {
            if (guarded && guarded->state() != QProcess::NotRunning) {
                guarded->kill();
            }
        });
    }
    Q_EMIT workerChanged();
}

bool
PhotoThumbnailRenderer::dispatch()
{
    if (_activeRequest.background && !_queue.empty()) {
        retry(_activeRequest, 0);

        return true;
    }
    if (_busyCheck && _busyCheck()) {
        defer();

        return true;
    }
    if (!_worker && startsSuspended()) {
        std::string message = "The thumbnail renderer failed to start several times in a row";
        if (!_lastStartError.isEmpty()) {
            message += ": " + _lastStartError.toStdString();
        }
        failActive(message, false, true);

        return true;
    }
    if (!_worker && !startWorker()) {
        failActive(resolveExecutable().isEmpty() ? "The thumbnail renderer program was not found" : "Cannot start the thumbnail renderer", false, true);

        return true;
    }
    _idleTimer.stop();
    if (!_outputDir) {
        _outputDir.reset(new QTemporaryDir);
        if (!_outputDir->isValid()) {
            _outputDir.reset();
            failActive("Cannot create a folder for the thumbnail", false, true);

            return true;
        }
    }
    _jobOutput = _outputDir->filePath(QStringLiteral("job%1.jpg").arg(++_jobId)).toStdString();
    watchJob();
    if (_worker->socket) {
        setStage(eRendering);
        sendJob();
    } else {
        setStage(eWaitingForWorker);
    }

    return true;
}

void
PhotoThumbnailRenderer::sendJob()
{
    _lastJobThreads = _activeRequest.background ? 1 : workerRenderThreads();
    QByteArray line = "JOB\t" + QByteArray::number(static_cast<qulonglong>(_jobId)) + "\t" + encode(_activeResolved.file) + "\t" + encode(_jobOutput) + "\t" + QByteArray::number(kLongEdge) + "\t" + QByteArray::number(_lastJobThreads) + "\n";
    _worker->socket->write(line);
    ++_jobsSent;
}

void
PhotoThumbnailRenderer::onWorkerConnection(std::uint64_t serial)
{
    if (!_worker || _worker->serial != serial || _worker->socket) {
        return;
    }
    _worker->socket = _worker->server->nextPendingConnection();
    if (!_worker->socket) {
        return;
    }
    _worker->server->close();
    _startFailures = 0;
    _startFailureClock.invalidate();
    _lastStartError.clear();
    connect(_worker->socket, &QLocalSocket::readyRead, this, [this, serial]() { onWorkerData(serial); });
    connect(_worker->socket, &QLocalSocket::disconnected, this, [this, serial]() {
        onWorkerGone(serial, QStringLiteral("The thumbnail renderer stopped while rendering this take"));
    });
    if (_stage == eWaitingForWorker) {
        setStage(eRendering);
        sendJob();
    }
}

void
PhotoThumbnailRenderer::onWorkerData(std::uint64_t serial)
{
    if (!_worker || _worker->serial != serial || !_worker->socket) {
        return;
    }
    _worker->input += _worker->socket->readAll();
    for (;;) {
        const int newline = _worker->input.indexOf('\n');
        if (newline < 0) {
            return;
        }
        const QByteArray line = _worker->input.left(newline);
        _worker->input.remove(0, newline + 1);
        const QList<QByteArray> fields = line.split('\t');
        if (fields.size() < 2 || fields.at(1).toULongLong() != _jobId || (_stage != eRendering && _stage != eCancelling)) {
            continue;
        }
        if (_stage == eCancelling && fields.at(0) == "CANCELLED") {
            _cancelTimer.stop();
            retry(_activeRequest, 0, true);
        } else if (fields.at(0) == "OK") {
            _lastWorkerThreads = fields.value(2).toInt();
            onJobResult(true, std::string());
        } else {
            onJobResult(false, decode(fields.value(2)));
        }
        if (!_worker || _worker->serial != serial) {
            return;
        }
    }
}

void
PhotoThumbnailRenderer::onJobResult(bool ok, const std::string& message)
{
    if (!ok) {
        failActive(message.empty() ? std::string("The take did not render an image") : message, true);

        return;
    }
    std::string jpeg;
    {
        QFile file(QString::fromStdString(_jobOutput));
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = file.readAll();
            jpeg.assign(bytes.constData(), static_cast<std::size_t>(bytes.size()));
        }
        file.remove();
    }
    if (jpeg.empty()) {
        failActive("The take rendered an empty image", true);

        return;
    }
    ++_renderCount;
    _errors.erase(_activeResolved.takeId);

    const std::string error = _catalogHeld ? std::string(PhotoCatalog::busyError())
                                           : _catalog->storeThumbnail(_activeRequest.imageId, _activeResolved.takeId, kLongEdge, _activeResolved.key, jpeg);
    if (error == PhotoCatalog::busyError()) {
        if (static_cast<int>(_pendingStores.size()) >= kMaxPendingStores) {
            _pendingStores.erase(_pendingStores.begin());
        }
        PendingStore pending;
        pending.imageId = _activeRequest.imageId;
        pending.takeId = _activeResolved.takeId;
        pending.key = _activeResolved.key;
        pending.jpeg = jpeg;
        _pendingStores.push_back(std::move(pending));
        schedulePump(kBusyRetryMs);
    } else if (!error.empty()) {
        qWarning().noquote() << QString::fromStdString("Cannot store a thumbnail: " + error);
    }
    deliver(_activeResolved, jpeg);
}

void
PhotoThumbnailRenderer::onWorkerGone(std::uint64_t serial, const QString& reason)
{
    if (!_worker || _worker->serial != serial) {
        return;
    }
    const bool hadJob = _stage == eWaitingForWorker || _stage == eRendering;
    const bool cancelling = _stage == eCancelling;
    const bool connected = _worker->socket != nullptr;
    const QString childError = _worker->errorText();
    retireWorker(true);
    if (!connected) {
        noteStartFailure();
        _lastStartError = childError;
    }
    QString message = reason;
    if (!childError.isEmpty()) {
        message += QStringLiteral(": ") + childError;
        if (appPTR) {
            appPTR->writeToErrorLog_mt_safe(QStringLiteral("Photo thumbnails"), QDateTime::currentDateTime(), message);
        }
    }
    if (cancelling) {
        retry(_activeRequest, 0, true);

        return;
    }
    if (!hadJob) {
        return;
    }
    // A child that never took the job says nothing about the take. One that died on it may have
    // been killed from outside, so only a second death is held against the take's content.
    if (!connected) {
        if (startsSuspended()) {
            failActive(message.toStdString(), false, true);
        } else {
            retry(_activeRequest, kBusyRetryMs);
        }

        return;
    }
    if (_activeRequest.workerDeaths < 1) {
        Request again = _activeRequest;
        ++again.workerDeaths;
        retry(again, 0);

        return;
    }
    failActive(message.toStdString(), true);
}

qint64
PhotoThumbnailRenderer::workerPid() const
{
    return (_worker && _worker->process) ? _worker->process->processId() : 0;
}

void
PhotoThumbnailRenderer::onIdle()
{
    if (_stage == eIdle && _queue.empty() && !hasBackground()) {
        retireWorker(false);
    }
}

void
PhotoThumbnailRenderer::onWatchdog()
{
    if (_stage != eWaitingForWorker && _stage != eRendering) {
        return;
    }
    retireWorker(true);
    failActive("The thumbnail renderer took too long on this take", true);
}

void
PhotoThumbnailRenderer::watchJob()
{
    _watchdogTimer.start(kJobTimeoutMs);
    _viewerTimer.start();
}

void
PhotoThumbnailRenderer::unwatchJob()
{
    _watchdogTimer.stop();
    _viewerTimer.stop();
    _preemptTimer.stop();
    _cancelTimer.stop();
    continueWorker();
}

void
PhotoThumbnailRenderer::onViewerCheck()
{
    // A cancelling child must run to answer.
    if (_stage == eCancelling) {
        return;
    }
    if (!_worker || (_stage != eWaitingForWorker && _stage != eRendering)) {
        unwatchJob();

        return;
    }
    const bool busy = _busyCheck && _busyCheck();
    if (busy && !_workerStopped) {
        const qint64 pid = workerPid();
        if (pid <= 0 || ::kill(static_cast<pid_t>(pid), SIGSTOP) != 0) {
            return;
        }
        _workerStopped = true;
        _watchdogRemainingMs = std::max(0, _watchdogTimer.remainingTime());
        _watchdogTimer.stop();
        Q_EMIT jobStateChanged();
    } else if (!busy && _workerStopped) {
        continueWorker();
        _watchdogTimer.start(_watchdogRemainingMs);
    }
}

// A stopped child neither exits when its socket closes nor answers, so every path that ends a job
// or the child lets it run again first.
void
PhotoThumbnailRenderer::continueWorker()
{
    if (!_workerStopped) {
        return;
    }
    _workerStopped = false;
    const qint64 pid = workerPid();
    if (pid > 0) {
        ::kill(static_cast<pid_t>(pid), SIGCONT);
    }
    Q_EMIT jobStateChanged();
}

void
PhotoThumbnailRenderer::setStage(Stage stage)
{
    const bool wasRendering = jobRendering();
    _stage = stage;
    if (jobRendering() != wasRendering) {
        Q_EMIT jobStateChanged();
    }
}

NATRON_NAMESPACE_EXIT
