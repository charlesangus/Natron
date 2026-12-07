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
#include <functional>
#include <map>
#include <thread>
#include <utility>
#include <vector>

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QFileSystemWatcher>
#include <QtCore/QMetaObject>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include "Engine/AssetGalleryScan.h"
#include "Engine/AssetGallerySidecar.h"
#include "Gui/AssetGalleryModel.h"

NATRON_NAMESPACE_ENTER

using AssetGalleryScan::AssetEntry;
using AssetGalleryScan::ScanReport;

namespace {

// Lets a burst of change notifications (a copy into the root, an atomic save) cost one pass.
const int kWatchSettleMs = 150;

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
    enum JobKindEnum {
        eJobScan,
        // Reads the sidecar and the top-level signature only.
        eJobProbe
    };

    struct Job {
        JobKindEnum kind = eJobScan;
        QStringList roots;
        QStringList allRoots;
        std::atomic<bool> cancelled { false };
    };

    typedef std::shared_ptr<Job> JobPtr;

    AssetGalleryScanner* q;
    AssetGalleryModel* model;
    QStringList roots;
    bool active = false;
    bool busy = false;

    JobPtr scan;
    QStringList scanDoneRoots;
    std::vector<JobPtr> running;
    std::thread scanTail;
    std::thread probeTail;

    std::map<QString, QStringList> scanErrors;
    std::map<QString, int> unreadable;
    std::map<QString, QString> sidecarErrors;
    std::map<QString, QString> signatures;

    QFileSystemWatcher* watcher = nullptr;
    QTimer probeTimer;
    QSet<QString> rootsToProbe;

    quint64 started = 0;
    quint64 finished = 0;
    quint64 cancelledCount = 0;
    quint64 reloads = 0;

    Implementation(AssetGalleryScanner* q,
                   AssetGalleryModel* model)
        : q(q)
        , model(model)
    {
    }

    void post(std::function<void()> call)
    {
        QMetaObject::invokeMethod(q, std::move(call), Qt::QueuedConnection);
    }

    void run(const JobPtr& job,
             std::thread previous)
    {
        if (previous.joinable()) {
            previous.join();
        }
        for (const QString& root : job->roots) {
            if (job->cancelled) {
                break;
            }
            const QString signature = topLevelSignature(root);
            const AssetGallerySidecar::LoadResult sidecar = AssetGallerySidecar::load(root);
            if (job->kind == eJobProbe) {
                post([this, root, signature, sidecar]() { onProbed(root, signature, sidecar); });
                continue;
            }
            post([this, job, root, signature, sidecar]() { onRootStarted(job, root, signature, sidecar); });
            const ScanReport report = AssetGalleryScan::scanRoot(root, AssetGalleryScan::nestedRoots(root, job->allRoots), job->cancelled, [this, job](std::vector<AssetEntry>&& batch) {
                std::shared_ptr<std::vector<AssetEntry>> shared = std::make_shared<std::vector<AssetEntry>>(std::move(batch));
                post([this, job, shared]() { onBatch(job, shared); });
            });
            if (report.cancelled || job->cancelled) {
                break;
            }
            post([this, job, root, report]() { onRootDone(job, root, report); });
        }
        post([this, job]() { onJobEnded(job); });
    }

    void launch(const JobPtr& job)
    {
        std::thread& tail = (job->kind == eJobScan) ? scanTail : probeTail;
        std::thread previous = std::move(tail);
        running.push_back(job);
        tail = std::thread([this, job, previous = std::move(previous)]() mutable { run(job, std::move(previous)); });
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
        scanDoneRoots.clear();
    }

    void startScan(const QStringList& wanted)
    {
        if (!active) {
            return;
        }
        QSet<QString> toScan;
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
        job->kind = eJobScan;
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

    void startProbe()
    {
        if (!active) {
            rootsToProbe.clear();

            return;
        }
        JobPtr job = std::make_shared<Job>();
        job->kind = eJobProbe;
        for (const QString& root : roots) {
            if (rootsToProbe.contains(root)) {
                job->roots.push_back(root);
            }
        }
        rootsToProbe.clear();
        if (!job->roots.isEmpty()) {
            launch(job);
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

    void updateWatching()
    {
        const QStringList watched = watcher->files() + watcher->directories();
        QStringList wanted;
        if (active) {
            for (const QString& root : roots) {
                if (QFileInfo(root).isDir()) {
                    wanted.push_back(root);
                    const QString sidecar = AssetGallerySidecar::sidecarPath(root);
                    if (QFileInfo::exists(sidecar)) {
                        wanted.push_back(sidecar);
                    }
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
        unreadable[root] = int(report.unreadableDirs.size());
        scanDoneRoots.push_back(root);
        updateWatching();
        Q_EMIT q->errorsChanged();
    }

    void onJobEnded(const JobPtr& job)
    {
        for (auto it = running.begin(); it != running.end(); ++it) {
            if (*it == job) {
                running.erase(it);
                break;
            }
        }
        if (job != scan) {
            return;
        }
        scan.reset();
        scanDoneRoots.clear();
        ++finished;
        setBusy(false);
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
            startScan(QStringList(root));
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
        forgetRemovedRoots(&unreadable);
        forgetRemovedRoots(&sidecarErrors);
        forgetRemovedRoots(&signatures);
    }

    void stop()
    {
        for (const JobPtr& job : running) {
            job->cancelled = true;
        }
        if (scanTail.joinable()) {
            scanTail.join();
        }
        if (probeTail.joinable()) {
            probeTail.join();
        }
    }
};

AssetGalleryScanner::AssetGalleryScanner(AssetGalleryModel* model,
                                         QObject* parent)
    : QObject(parent)
    , _imp(new Implementation(this, model))
{
    _imp->watcher = new QFileSystemWatcher(this);
    _imp->probeTimer.setSingleShot(true);
    _imp->probeTimer.setInterval(kWatchSettleMs);
    QObject::connect(&_imp->probeTimer, &QTimer::timeout, this, [this]() { _imp->startProbe(); });
    QObject::connect(_imp->watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString& path) { _imp->requestProbe(path); });
    QObject::connect(_imp->watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        for (const QString& root : _imp->roots) {
            if (AssetGallerySidecar::sidecarPath(root) == path) {
                _imp->requestProbe(root);
            }
        }
    });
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

int
AssetGalleryScanner::unreadableFolderCount() const
{
    int count = 0;
    for (const auto& root : _imp->unreadable) {
        count += root.second;
    }

    return count;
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
