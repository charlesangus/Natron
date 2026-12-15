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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Gui/AssetGalleryScanner.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QFileSystemWatcher>
#include <QtCore/QMetaObject>
#include <QtCore/QSet>
#include <QtCore/QThread>
#include <QtCore/QTimer>

#include "Engine/AssetGalleryScan.h"
#include "Gui/AssetGalleryModel.h"

NATRON_NAMESPACE_ENTER

using AssetGalleryScan::AssetEntry;
using AssetGalleryScan::ScanReport;

namespace {

// Lets a burst of change notifications (a copy into the root, an atomic save) cost one pass.
const int kWatchSettleMs = 150;

// Long enough for a walk or a sidecar write to notice the cancel, short enough that closing the
// panel never hangs on a disk that stopped answering.
const int kStopWaitMs = 300;

// The names and times of a root's top-level entries: the watcher only says the root changed, and
// a sidecar save (written beside it, then renamed over it) must not rescan the whole library.
QString
topLevelSignature(const QString& root)
{
    const QFileInfoList entries = QDir(root).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
    QStringList parts;
    const QString sidecarName = QString::fromUtf8(kAssetGallerySidecarFileName);
    for (const QFileInfo& info : entries) {
        if (info.fileName().startsWith(sidecarName)) {
            continue;
        }
        parts.push_back(info.fileName() + QLatin1Char('\t') + QString::number(info.lastModified().toMSecsSinceEpoch()));
    }

    return parts.join(QLatin1Char('\n'));
}

} // anon namespace

struct AssetGalleryScanner::Implementation {
    struct Job {
        QStringList roots;
        QStringList allRoots;
        std::atomic<bool> cancelled { false };
    };

    typedef std::shared_ptr<Job> JobPtr;

    // Owned jointly with the worker threads, which may outlive the scanner when a disk hangs: once
    // imp is cleared nothing they report reaches the main thread.
    struct Shared {
        std::mutex mutex;
        std::condition_variable wake;
        Implementation* imp = nullptr;
        AssetGalleryScanner* receiver = nullptr;
        JobPtr pending;
        bool stopping = false;
        bool workerExited = false;

        void post(std::function<void(Implementation*)> call)
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!imp) {
                return;
            }
            Implementation* target = imp;
            QMetaObject::invokeMethod(receiver, [target, call = std::move(call)]() { call(target); }, Qt::QueuedConnection);
        }
    };

    typedef std::shared_ptr<Shared> SharedPtr;

    // Touched only on the file thread.
    struct Watching {
        QFileSystemWatcher* watcher = nullptr;
    };

    AssetGalleryScanner* q;
    AssetGalleryModel* model;
    QStringList roots;
    bool active = false;
    bool busy = false;

    SharedPtr shared;
    std::thread worker;
    QThread* fileThread = nullptr;
    QObject* fileContext = nullptr;
    std::shared_ptr<Watching> watching;

    JobPtr scan;
    QStringList scanStartedRoots;
    QStringList scanDoneRoots;
    QSet<QString> rootsToRescan;

    std::map<QString, QStringList> scanErrors;
    std::map<QString, QString> sidecarErrors;
    std::map<QString, QString> signatures;

    QTimer probeTimer;
    QSet<QString> rootsToProbe;
    bool probing = false;

    quint64 started = 0;
    quint64 finished = 0;
    quint64 cancelledCount = 0;
    quint64 reloads = 0;

    Implementation(AssetGalleryScanner* q,
                   AssetGalleryModel* model)
        : q(q)
        , model(model)
        , shared(std::make_shared<Shared>())
        , watching(std::make_shared<Watching>())
    {
        shared->imp = this;
        shared->receiver = q;
        fileThread = new QThread();
        fileThread->setObjectName(QString::fromUtf8("AssetGalleryFiles"));
        fileContext = new QObject();
        fileContext->moveToThread(fileThread);
        QObject::connect(fileThread, &QThread::finished, fileContext, &QObject::deleteLater);
        fileThread->start();
    }

    void runOnFileThread(std::function<void()> call)
    {
        QMetaObject::invokeMethod(fileContext, [call = std::move(call)]() { call(); }, Qt::QueuedConnection);
    }

    static void runScan(const SharedPtr& shared,
                        const JobPtr& job)
    {
        for (const QString& root : job->roots) {
            if (job->cancelled) {
                break;
            }
            const QString signature = topLevelSignature(root);
            const AssetGallerySidecar::LoadResult sidecar = AssetGallerySidecar::load(root);
            shared->post([job, root, signature, sidecar](Implementation* imp) { imp->onRootStarted(job, root, signature, sidecar); });
            const ScanReport report = AssetGalleryScan::scanRoot(root, AssetGalleryScan::nestedRoots(root, job->allRoots), job->cancelled, [&shared, job](std::vector<AssetEntry>&& batch) {
                std::shared_ptr<std::vector<AssetEntry>> moved = std::make_shared<std::vector<AssetEntry>>(std::move(batch));
                shared->post([job, moved](Implementation* imp) { imp->onBatch(job, moved); });
            });
            if (report.cancelled || job->cancelled) {
                break;
            }
            shared->post([job, root, report](Implementation* imp) { imp->onRootDone(job, root, report); });
        }
        shared->post([job](Implementation* imp) { imp->onJobEnded(job); });
    }

    static void scanLoop(SharedPtr shared)
    {
        for (;;) {
            JobPtr job;
            {
                std::unique_lock<std::mutex> lock(shared->mutex);
                shared->wake.wait(lock, [&shared]() { return shared->stopping || shared->pending; });
                if (shared->stopping) {
                    break;
                }
                job = std::move(shared->pending);
                shared->pending.reset();
            }
            runScan(shared, job);
        }
        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->workerExited = true;
        }
        shared->wake.notify_all();
    }

    void launch(const JobPtr& job)
    {
        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->pending = job;
        }
        shared->wake.notify_all();
        if (!worker.joinable()) {
            worker = std::thread(&Implementation::scanLoop, shared);
        }
    }

    void setBusy(bool newBusy)
    {
        if (newBusy == busy) {
            return;
        }
        busy = newBusy;
        Q_EMIT q->busyChanged(busy);
    }

    void cancelScan()
    {
        if (!scan) {
            return;
        }
        scan->cancelled = true;
        ++cancelledCount;
        scan.reset();
        scanStartedRoots.clear();
        scanDoneRoots.clear();
    }

    void startScan(const QStringList& wanted)
    {
        if (!active) {
            return;
        }
        QSet<QString> toScan = rootsToRescan;
        rootsToRescan.clear();
        for (const QString& root : wanted) {
            toScan.insert(root);
        }
        if (scan) {
            for (const QString& root : scan->roots) {
                if (!scanDoneRoots.contains(root)) {
                    toScan.insert(root);
                }
            }
            cancelScan();
        }
        JobPtr job = std::make_shared<Job>();
        job->allRoots = roots;
        for (const QString& root : roots) {
            if (toScan.contains(root)) {
                job->roots.push_back(root);
            }
        }
        if (job->roots.isEmpty()) {
            setBusy(false);

            return;
        }
        scan = job;
        ++started;
        setBusy(true);
        launch(job);
    }

    // A change seen while another root is being walked waits for that walk instead of restarting it.
    void rescanChanged(const QString& root)
    {
        if (!scan) {
            startScan(QStringList(root));

            return;
        }
        if (scan->roots.contains(root) && !scanStartedRoots.contains(root)) {
            return;
        }
        rootsToRescan.insert(root);
    }

    void startProbe()
    {
        if (!active) {
            rootsToProbe.clear();

            return;
        }
        if (probing) {
            return;
        }
        QStringList toProbe;
        for (const QString& root : roots) {
            if (rootsToProbe.contains(root)) {
                toProbe.push_back(root);
            }
        }
        rootsToProbe.clear();
        if (toProbe.isEmpty()) {
            return;
        }
        probing = true;
        SharedPtr target = shared;
        runOnFileThread([target, toProbe]() {
            for (const QString& root : toProbe) {
                const QString signature = topLevelSignature(root);
                const AssetGallerySidecar::LoadResult sidecar = AssetGallerySidecar::load(root);
                target->post([root, signature, sidecar](Implementation* imp) { imp->onProbed(root, signature, sidecar); });
            }
            target->post([](Implementation* imp) { imp->onProbesDone(); });
        });
    }

    void onProbesDone()
    {
        probing = false;
        if (!rootsToProbe.isEmpty()) {
            probeTimer.start();
        }
    }

    void requestProbe(const QString& root)
    {
        if (!active || !roots.contains(root)) {
            return;
        }
        rootsToProbe.insert(root);
        probeTimer.start();
    }

    void onSidecarChanged(const QString& path)
    {
        for (const QString& root : roots) {
            if (AssetGallerySidecar::sidecarPath(root) == path) {
                requestProbe(root);
            }
        }
    }

    void updateWatching()
    {
        const QStringList wantedRoots = active ? roots : QStringList();
        SharedPtr target = shared;
        std::shared_ptr<Watching> state = watching;
        QObject* context = fileContext;
        runOnFileThread([target, state, context, wantedRoots]() {
            if (!state->watcher) {
                state->watcher = new QFileSystemWatcher(context);
                QObject::connect(state->watcher, &QFileSystemWatcher::directoryChanged, context, [target](const QString& path) {
                    target->post([path](Implementation* imp) { imp->requestProbe(path); });
                });
                QObject::connect(state->watcher, &QFileSystemWatcher::fileChanged, context, [target](const QString& path) {
                    target->post([path](Implementation* imp) { imp->onSidecarChanged(path); });
                });
            }
            QFileSystemWatcher* watcher = state->watcher;
            const QStringList watched = watcher->files() + watcher->directories();
            QStringList wanted;
            for (const QString& root : wantedRoots) {
                if (QFileInfo(root).isDir()) {
                    wanted.push_back(root);
                    const QString sidecar = AssetGallerySidecar::sidecarPath(root);
                    if (QFileInfo::exists(sidecar)) {
                        wanted.push_back(sidecar);
                    }
                }
            }
            QStringList stale;
            for (const QString& path : watched) {
                if (!wanted.contains(path)) {
                    stale.push_back(path);
                }
            }
            if (!stale.isEmpty()) {
                watcher->removePaths(stale);
            }
            QStringList fresh;
            for (const QString& path : wanted) {
                if (!watched.contains(path)) {
                    fresh.push_back(path);
                }
            }
            if (!fresh.isEmpty()) {
                watcher->addPaths(fresh);
            }
        });
    }

    void storeSidecar(const QString& root,
                      const AssetGallerySidecar::LoadResult& sidecar)
    {
        model->setSidecar(root, sidecar);
        sidecarErrors[root] = sidecar.error;
        updateWatching();
        Q_EMIT q->errorsChanged();
    }

    void onRootStarted(const JobPtr& job,
                       const QString& root,
                       const QString& signature,
                       const AssetGallerySidecar::LoadResult& sidecar)
    {
        if ((job != scan) || !roots.contains(root)) {
            return;
        }
        scanStartedRoots.push_back(root);
        signatures[root] = signature;
        model->beginRescan(root);
        storeSidecar(root, sidecar);
    }

    void onBatch(const JobPtr& job,
                 const std::shared_ptr<std::vector<AssetEntry>>& batch)
    {
        if (job != scan) {
            return;
        }
        model->addBatch(std::move(*batch));
    }

    void onRootDone(const JobPtr& job,
                    const QString& root,
                    const ScanReport& report)
    {
        if ((job != scan) || !roots.contains(root)) {
            return;
        }
        model->endRescan(root);
        QStringList lines;
        for (const QString& error : report.errors) {
            lines.push_back(error.contains(root) ? error : (root + QString::fromUtf8(": ") + error));
        }
        for (const QString& dir : report.unreadableDirs) {
            lines.push_back(AssetGalleryScanner::tr("Cannot list %1").arg(dir));
        }
        scanErrors[root] = lines;
        scanDoneRoots.push_back(root);
        updateWatching();
        Q_EMIT q->errorsChanged();
    }

    void onJobEnded(const JobPtr& job)
    {
        if (job != scan) {
            return;
        }
        scan.reset();
        scanStartedRoots.clear();
        scanDoneRoots.clear();
        ++finished;
        if (rootsToRescan.isEmpty()) {
            setBusy(false);
        } else {
            startScan(QStringList());
        }
        Q_EMIT q->scanFinished();
    }

    void onProbed(const QString& root,
                  const QString& signature,
                  const AssetGallerySidecar::LoadResult& sidecar)
    {
        if (!active || !roots.contains(root)) {
            return;
        }
        ++reloads;
        storeSidecar(root, sidecar);
        const auto known = signatures.find(root);
        if ((known != signatures.end()) && (known->second != signature)) {
            rescanChanged(root);
        }
    }

    template <typename Map>
    void forgetRemovedRoots(Map* byRoot)
    {
        for (auto it = byRoot->begin(); it != byRoot->end();) {
            if (roots.contains(it->first)) {
                ++it;
            } else {
                it = byRoot->erase(it);
            }
        }
    }

    void forgetRemovedRoots()
    {
        forgetRemovedRoots(&scanErrors);
        forgetRemovedRoots(&sidecarErrors);
        forgetRemovedRoots(&signatures);
        for (auto it = rootsToRescan.begin(); it != rootsToRescan.end();) {
            if (roots.contains(*it)) {
                ++it;
            } else {
                it = rootsToRescan.erase(it);
            }
        }
    }

    void stop()
    {
        probeTimer.stop();
        {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->imp = nullptr;
            shared->receiver = nullptr;
            shared->stopping = true;
            shared->pending.reset();
            if (scan) {
                scan->cancelled = true;
            }
        }
        shared->wake.notify_all();
        if (worker.joinable()) {
            bool exited = false;
            {
                std::unique_lock<std::mutex> lock(shared->mutex);
                exited = shared->wake.wait_for(lock, std::chrono::milliseconds(kStopWaitMs), [this]() { return shared->workerExited; });
            }
            if (exited) {
                worker.join();
            } else {
                worker.detach();
            }
        }
        fileThread->quit();
        if (fileThread->wait(kStopWaitMs)) {
            delete fileThread;
        } else {
            QObject::connect(fileThread, &QThread::finished, fileThread, &QObject::deleteLater);
        }
        fileThread = nullptr;
    }
};

AssetGalleryScanner::AssetGalleryScanner(AssetGalleryModel* model,
                                         QObject* parent)
    : QObject(parent)
    , _imp(new Implementation(this, model))
{
    _imp->probeTimer.setSingleShot(true);
    _imp->probeTimer.setInterval(kWatchSettleMs);
    QObject::connect(&_imp->probeTimer, &QTimer::timeout, this, [this]() { _imp->startProbe(); });
}

AssetGalleryScanner::~AssetGalleryScanner()
{
    _imp->stop();
}

void
AssetGalleryScanner::setRoots(const QStringList& roots)
{
    if (roots == _imp->roots) {
        return;
    }
    _imp->roots = roots;
    _imp->model->setRoots(roots);
    _imp->forgetRemovedRoots();
    _imp->rootsToProbe.clear();
    if (_imp->active) {
        _imp->updateWatching();
        _imp->cancelScan();
        _imp->startScan(roots);
    }
    Q_EMIT errorsChanged();
}

QStringList
AssetGalleryScanner::roots() const
{
    return _imp->roots;
}

void
AssetGalleryScanner::setActive(bool active)
{
    if (active == _imp->active) {
        return;
    }
    _imp->active = active;
    if (active) {
        _imp->updateWatching();
        refresh();
    } else {
        _imp->probeTimer.stop();
        _imp->rootsToProbe.clear();
        _imp->rootsToRescan.clear();
        _imp->cancelScan();
        _imp->setBusy(false);
        _imp->updateWatching();
    }
}

bool
AssetGalleryScanner::isActive() const
{
    return _imp->active;
}

void
AssetGalleryScanner::refresh()
{
    _imp->startScan(_imp->roots);
}

bool
AssetGalleryScanner::isBusy() const
{
    return _imp->busy;
}

QStringList
AssetGalleryScanner::errors() const
{
    QStringList lines;
    for (const QString& root : _imp->roots) {
        const auto scanned = _imp->scanErrors.find(root);
        if (scanned != _imp->scanErrors.end()) {
            lines += scanned->second;
        }
        const auto sidecar = _imp->sidecarErrors.find(root);
        if ((sidecar != _imp->sidecarErrors.end()) && !sidecar->second.isEmpty()) {
            lines.push_back(sidecar->second);
        }
    }

    return lines;
}

void
AssetGalleryScanner::canonicalize(const QStringList& paths,
                                  const std::function<void(const QStringList&)>& done)
{
    Implementation::SharedPtr target = _imp->shared;
    _imp->runOnFileThread([target, paths, done]() {
        const QStringList canonical = AssetGalleryScan::canonicalRoots(paths);
        target->post([canonical, done](Implementation*) { done(canonical); });
    });
}

void
AssetGalleryScanner::applySidecarEdit(const QString& root,
                                      const AssetGallerySidecar::Edit& edit,
                                      const std::function<void(bool ok, const QString& error)>& done)
{
    Implementation::SharedPtr target = _imp->shared;
    _imp->runOnFileThread([target, root, edit, done]() {
        QString error;
        const bool ok = AssetGallerySidecar::apply(root, edit, &error);
        AssetGallerySidecar::LoadResult sidecar;
        if (ok) {
            sidecar = AssetGallerySidecar::load(root);
        }
        target->post([root, ok, error, sidecar, done](Implementation* imp) {
            if (ok && imp->roots.contains(root)) {
                imp->storeSidecar(root, sidecar);
            }
            done(ok, error);
        });
    });
}

quint64
AssetGalleryScanner::scansStarted() const
{
    return _imp->started;
}

quint64
AssetGalleryScanner::scansFinished() const
{
    return _imp->finished;
}

quint64
AssetGalleryScanner::scansCancelled() const
{
    return _imp->cancelledCount;
}

quint64
AssetGalleryScanner::sidecarReloads() const
{
    return _imp->reloads;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_AssetGalleryScanner.cpp"
