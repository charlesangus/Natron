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

#include "PhotoLibraryModel.h"

#include <algorithm>
#include <limits>
#include <map>
#include <utility>

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QBuffer>
#include <QtCore/QDataStream>
#include <QtCore/QIODevice>
#include <QtCore/QMetaObject>
#include <QtCore/QRunnable>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtGui/QColor>

#include "Engine/Photo/PhotoMetadata.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kMaxQueuedThumbnails = 512;
constexpr int kMaxCachedThumbnails = 4096;
constexpr int kCatalogHitsPerTick = 32;
constexpr int kLoadRetryMs = 250;
constexpr int kScanBatch = 64;
constexpr int kScanTickMs = 20;
constexpr int kScanBusyRetryMs = 1000;
constexpr int kScanHighWater = 256;
constexpr int kScanCountWindow = 4096;
constexpr int kScanLowWater = 64;

// Keeps a cancelled load's wait to a fraction of a millisecond.
constexpr std::size_t kRowsPerCancelCheck = 4096;

constexpr unsigned kDisplayedFields = PhotoCatalog::eFieldRating | PhotoCatalog::eFieldPick | PhotoCatalog::eFieldLabel | PhotoCatalog::eFieldSidecarState | PhotoCatalog::eFieldTakes;

QString
joinPath(const QString& folder, const QString& fileName)
{
    return folder.endsWith(QLatin1Char('/')) ? folder + fileName : folder + QLatin1Char('/') + fileName;
}

} // namespace

PhotoLibraryModel::PhotoLibraryModel(QObject* parent)
    : QAbstractListModel(parent)
    , _pool(new QThreadPool)
    , _loadPool(new QThreadPool)
{
    _pool->setMaxThreadCount(std::max(1, std::min(4, QThread::idealThreadCount() / 2)));
    _loadPool->setMaxThreadCount(1);
    _placeholder = QPixmap(64, 64);
    _placeholder.fill(QColor(48, 48, 48));
    connect(&_renderer, &PhotoThumbnailRenderer::thumbnailReady, this, [this](qlonglong imageId, qlonglong requestedTakeId, qlonglong, const QByteArray& jpeg) {
        onRenderedBytes(imageId, requestedTakeId, jpeg);
        setProperty("natronPhotoLibraryRendered", _renderer.renderCount());
        countThumbnailWorkDone();
        updateBackgroundCount();
        if (_scanActive && _renderer.backgroundQueued() <= kScanLowWater) {
            scheduleScan(0);
        }
    });
    _renderRetryTimer.setSingleShot(true);
    _renderRetryTimer.setInterval(PhotoThumbnailRenderer::kStartRetryMs);
    connect(&_renderRetryTimer, &QTimer::timeout, this, [this]() { expireRetryableErrors(); });
    _loadRetryTimer.setSingleShot(true);
    _loadRetryTimer.setInterval(kLoadRetryMs);
    connect(&_loadRetryTimer, &QTimer::timeout, this, [this]() { load(); });
    connect(&_renderer, &PhotoThumbnailRenderer::thumbnailFailed, this, [this](qlonglong imageId, qlonglong requestedTakeId, const QString& error, bool retryable) {
        onRenderFailed(imageId, requestedTakeId, error, retryable);
        setProperty("natronPhotoLibraryRenderFailed", property("natronPhotoLibraryRenderFailed").toInt() + 1);
        countThumbnailWorkDone();
        updateBackgroundCount();
        if (_scanActive && _renderer.backgroundQueued() <= kScanLowWater) {
            scheduleScan(0);
        }
    });
    _scanTimer.setSingleShot(true);
    connect(&_scanTimer, &QTimer::timeout, this, [this]() { scanTick(); });
    connect(&_renderer, &PhotoThumbnailRenderer::workerChanged, this, [this]() { updateThumbnailWork(); });
    connect(&_renderer, &PhotoThumbnailRenderer::jobStateChanged, this, [this]() { updateThumbnailWork(); });
}

PhotoLibraryModel::~PhotoLibraryModel()
{
    _subscription.reset();
    stopLoad();
    _pool->clear();
    _pool->waitForDone();
}

QString
PhotoLibraryModel::sourceKeyFor(std::int64_t mtime, bool embedded)
{
    return (embedded ? QStringLiteral("preview:") : QStringLiteral("image:")) + QString::number(mtime);
}

void
PhotoLibraryModel::setCatalog(PhotoCatalog* catalog)
{
    _subscription.reset();
    // The worker reads the old catalog, which may be destroyed as soon as this returns.
    stopLoad();
    _changesDuringLoad.clear();
    _scanActive = false;
    _scanUnread = 0;
    _scanCounted = true;
    _scanTimer.stop();
    _regenerations.clear();
    _regenerationDropped = false;
    _takesChangedImages.clear();
    _catalog = catalog;
    ++_generation;
    _expanded.clear();
    _thumbnails.clear();
    _thumbnailOrder.clear();
    _queue.clear();
    _requested.clear();
    _inFlight.clear();
    _failed.clear();
    _cacheUnusable.clear();
    _rendered.clear();
    _renderedOrder.clear();
    _renderErrors.clear();
    _retryableRenderErrors.clear();
    _renderRetryTimer.stop();
    _renderer.setCatalog(catalog);
    if (!_rows.empty()) {
        // The rows name the previous catalog's images; none may reach the new one.
        beginResetModel();
        _rows.clear();
        _folders.clear();
        _folderIndexByPath.clear();
        _unknownKeywords.clear();
        _scopeCollections.clear();
        rebuildIndex();
        endResetModel();
    }
    _subscription.subscribe(_catalog, nullptr, [this](const PhotoCatalog::Change& change) { applyChange(change); });
    load();
    updateBackgroundCount();
    startBackgroundScan();
}

void
PhotoLibraryModel::setFolderFilter(std::int64_t folderId, bool includeSubfolders)
{
    PhotoCatalog::QueryScope scope;
    if (folderId != 0) {
        scope.kind = PhotoCatalog::QueryScope::Kind::eFolder;
        scope.id = folderId;
        scope.includeSubfolders = includeSubfolders;
    }
    setScope(scope);
}

void
PhotoLibraryModel::setScope(const PhotoCatalog::QueryScope& scope)
{
    if (scope.kind == _scope.kind && scope.id == _scope.id && scope.includeSubfolders == _scope.includeSubfolders) {
        return;
    }
    _scope = scope;
    load();
}

void
PhotoLibraryModel::setFilter(const PhotoFilter& filter)
{
    if (filter == _filter) {
        return;
    }
    _filter = filter;
    load();
}

void
PhotoLibraryModel::refresh()
{
    load();
    startBackgroundScan();
}

PhotoLibraryModel::Row
PhotoLibraryModel::imageRowFrom(const PhotoCatalog::ImageRow& image, QStringList* folders, QHash<QString, int>* folderIndexByPath)
{
    Row row;
    row.imageId = image.id;
    const QString folder = QString::fromStdString(image.folder);
    auto it = folderIndexByPath->find(folder);
    if (it == folderIndexByPath->end()) {
        it = folderIndexByPath->insert(folder, folders->size());
        folders->push_back(folder);
    }
    row.folderIndex = it.value();
    row.fileName = QString::fromStdString(image.filename);
    row.mtime = image.mtime;
    row.rating = image.rating;
    row.pick = image.pick;
    row.label = static_cast<int>(image.label);
    row.takeCount = image.takeCount;
    row.missing = image.missing;
    row.sidecarNewer = image.sidecarNewer;
    return row;
}

PhotoLibraryModel::Row
PhotoLibraryModel::makeImageRow(const PhotoCatalog::ImageRow& image)
{
    return imageRowFrom(image, &_folders, &_folderIndexByPath);
}

PhotoLibraryModel::Row
PhotoLibraryModel::makeTakeRow(const Row& image, const PhotoCatalog::TakeRow& take)
{
    Row row = image;
    row.takeId = take.id;
    row.takeName = QString::fromStdString(take.name);
    row.takeVersion = take.latestVersion;
    row.rating = take.rating;
    row.pick = take.pick;
    row.label = static_cast<int>(take.label);
    row.sidecarNewer = false;
    return row;
}

std::vector<PhotoLibraryModel::Row>
PhotoLibraryModel::takeRowsOf(const Row& image)
{
    std::vector<Row> rows;
    std::vector<PhotoCatalog::TakeRow> takes;
    const std::string error = _catalog ? _catalog->takesOfImage(image.imageId, &takes) : std::string();
    if (!error.empty()) {
        _lastError = QString::fromStdString(error);
        return rows;
    }
    rows.reserve(takes.size());
    for (const PhotoCatalog::TakeRow& take : takes) {
        rows.push_back(makeTakeRow(image, take));
    }
    return rows;
}

void
PhotoLibraryModel::load()
{
    _loadRetryTimer.stop();
    ++_loadGeneration;
    if (_loadWatcher) {
        // One worker at a time: the running one is told to stop, and its finish starts this one.
        _loadCancel->store(true);
        _catalog->wakePreemptibleReads();
        _loadQueued = true;
        return;
    }
    startLoad();
}

void
PhotoLibraryModel::startLoad()
{
    _loadQueued = false;
    if (!_catalog) {
        LoadResult empty;
        empty.generation = _loadGeneration;
        applyLoad(empty);
        return;
    }
    setLoading(true);
    _loadCancel = std::make_shared<std::atomic<bool>>(false);
    QFutureWatcher<LoadResultPtr>* watcher = new QFutureWatcher<LoadResultPtr>(this);
    _loadWatcher = watcher;
    connect(watcher, &QFutureWatcher<LoadResultPtr>::finished, this, [this, watcher]() { finishLoad(watcher); });
    watcher->setFuture(QtConcurrent::run(_loadPool.get(), &PhotoLibraryModel::runLoad, _catalog, _filter, _scope, _expanded, _loadCancel, _loadGeneration));
}

void
PhotoLibraryModel::stopLoad()
{
    _loadRetryTimer.stop();
    _loadQueued = false;
    if (_loadWatcher) {
        _loadCancel->store(true);
        _catalog->wakePreemptibleReads();
        // Cancelled, the worker's query is interrupted within a few thousand SQLite steps.
        _loadWatcher->waitForFinished();
        _loadWatcher->disconnect(this);
        _loadWatcher->deleteLater();
        _loadWatcher = nullptr;
    }
    setLoading(false);
}

void
PhotoLibraryModel::holdThumbnailReads(bool held)
{
    if (held == _thumbnailReadsHeld) {
        return;
    }
    _thumbnailReadsHeld = held;
    _renderer.holdCatalog(_loading || _thumbnailReadsHeld);
    if (!held) {
        scheduleThumbnailQueue();
        resumeScan();
    }
}

void
PhotoLibraryModel::setLoading(bool loading)
{
    if (loading == _loading) {
        return;
    }
    _loading = loading;
    // A catalog call on this thread would interrupt the listing query, and an interrupted load starts over.
    _renderer.holdCatalog(_loading || _thumbnailReadsHeld);
    if (!loading) {
        resumeScan();
    }
    Q_EMIT loadingChanged(loading);
}

PhotoLibraryModel::LoadResultPtr
PhotoLibraryModel::runLoad(PhotoCatalog* catalog, const PhotoFilter& filter, const PhotoCatalog::QueryScope& scope,
                           const QSet<std::int64_t>& expanded, const std::shared_ptr<std::atomic<bool>>& cancel, std::uint64_t generation)
{
    LoadResultPtr result = std::make_shared<LoadResult>();
    result->generation = generation;
    result->expanded = expanded;
    PhotoCatalog::PreemptibleReads reads(*catalog, cancel.get());
    std::vector<PhotoCatalog::ImageRow> images;
    PhotoCatalog::QueryInfo info;
    result->error = catalog->queryImages(filter, scope, &images, &info);
    if (reads.interrupted() || cancel->load()) {
        result->interrupted = true;
        return result;
    }
    if (!result->error.empty()) {
        return result;
    }
    for (const std::string& path : info.unknownKeywords) {
        result->unknownKeywords.push_back(QString::fromStdString(path));
    }
    for (std::int64_t id : info.collections) {
        result->collections.insert(id);
    }
    result->rows.reserve(images.size());
    std::size_t sinceCancelCheck = 0;
    for (const PhotoCatalog::ImageRow& image : images) {
        if (++sinceCancelCheck == kRowsPerCancelCheck) {
            sinceCancelCheck = 0;
            if (cancel->load()) {
                result->interrupted = true;
                return result;
            }
        }
        result->rows.push_back(imageRowFrom(image, &result->folders, &result->folderIndexByPath));
        if (image.takeCount <= 0 || !expanded.contains(image.id)) {
            continue;
        }
        std::vector<PhotoCatalog::TakeRow> takes;
        const std::string error = catalog->takesOfImage(image.id, &takes);
        if (reads.interrupted() || cancel->load()) {
            result->interrupted = true;
            return result;
        }
        if (!error.empty()) {
            result->takesError = error;
            continue;
        }
        const Row imageRow = result->rows.back();
        for (const PhotoCatalog::TakeRow& take : takes) {
            result->rows.push_back(makeTakeRow(imageRow, take));
        }
    }
    return result;
}

void
PhotoLibraryModel::finishLoad(QFutureWatcher<LoadResultPtr>* watcher)
{
    watcher->deleteLater();
    if (watcher != _loadWatcher) {
        return;
    }
    _loadWatcher = nullptr;
    const LoadResultPtr result = watcher->result();
    // Superseded, or cut short by a GUI-thread catalog call: run the latest request again.
    if (_loadQueued || result->generation != _loadGeneration || result->interrupted) {
        startLoad();
        return;
    }
    if (result->error == PhotoCatalog::busyError()) {
        // Still loading: the rows shown are stale until the retry lands.
        _loadRetryTimer.start();
        return;
    }
    applyLoad(*result);
}

void
PhotoLibraryModel::applyLoad(LoadResult& result)
{
    beginResetModel();
    _queue.clear();
    _requested.clear();
    _rows.swap(result.rows);
    _folders.swap(result.folders);
    _folderIndexByPath.swap(result.folderIndexByPath);
    _unknownKeywords.swap(result.unknownKeywords);
    _scopeCollections.swap(result.collections);
    _lastError = QString::fromStdString(!result.error.empty() ? result.error : result.takesError);
    if (!result.error.empty()) {
        _rows.clear();
        _folders.clear();
        _folderIndexByPath.clear();
        _unknownKeywords.clear();
    }
    rebuildIndex();
    reconcileStacks(result.expanded);
    endResetModel();
    setLoading(false);
    // Edits that landed while the worker ran may be missing from its rows.
    std::vector<PhotoCatalog::Change> deferred;
    deferred.swap(_changesDuringLoad);
    for (const PhotoCatalog::Change& change : deferred) {
        applyChange(change);
    }
    Q_EMIT loaded();
}

void
PhotoLibraryModel::rebuildIndex()
{
    _imageRows.clear();
    _takeRows.clear();
    _imageRows.reserve(static_cast<int>(_rows.size()));
    for (int i = 0; i < static_cast<int>(_rows.size()); ++i) {
        if (_rows[i].takeId < 0) {
            _imageRows.insert(_rows[i].imageId, i);
        } else {
            _takeRows.insert(_rows[i].takeId, i);
        }
    }
}

int
PhotoLibraryModel::rowOfImage(std::int64_t imageId) const
{
    return _imageRows.value(imageId, -1);
}

int
PhotoLibraryModel::rowOfTake(std::int64_t takeId) const
{
    return _takeRows.value(takeId, -1);
}

int
PhotoLibraryModel::takeRowCountAfter(int imageRow) const
{
    int n = 0;
    while (imageRow + 1 + n < static_cast<int>(_rows.size()) && _rows[imageRow + 1 + n].takeId >= 0) {
        ++n;
    }
    return n;
}

void
PhotoLibraryModel::insertTakeRows(int imageRow, const std::vector<Row>& takes)
{
    if (takes.empty()) {
        return;
    }
    beginInsertRows(QModelIndex(), imageRow + 1, imageRow + static_cast<int>(takes.size()));
    _rows.insert(_rows.begin() + imageRow + 1, takes.begin(), takes.end());
    rebuildIndex();
    endInsertRows();
}

void
PhotoLibraryModel::removeTakeRows(int imageRow)
{
    const int n = takeRowCountAfter(imageRow);
    if (n == 0) {
        return;
    }
    beginRemoveRows(QModelIndex(), imageRow + 1, imageRow + n);
    _rows.erase(_rows.begin() + imageRow + 1, _rows.begin() + imageRow + 1 + n);
    rebuildIndex();
    endRemoveRows();
}

void
PhotoLibraryModel::reconcileStacks(const QSet<std::int64_t>& loadedExpanded)
{
    // Stacks toggled while the worker ran: its rows follow the set it was handed.
    std::vector<std::int64_t> toggled;
    for (std::int64_t id : loadedExpanded) {
        if (!_expanded.contains(id)) {
            toggled.push_back(id);
        }
    }
    for (std::int64_t id : _expanded) {
        if (!loadedExpanded.contains(id)) {
            toggled.push_back(id);
        }
    }
    for (std::int64_t id : toggled) {
        const int row = rowOfImage(id);
        if (row < 0) {
            continue;
        }
        const int shown = takeRowCountAfter(row);
        _rows.erase(_rows.begin() + row + 1, _rows.begin() + row + 1 + shown);
        if (_expanded.contains(id)) {
            if (_rows[row].takeCount > 0) {
                const std::vector<Row> takes = takeRowsOf(_rows[row]);
                _rows.insert(_rows.begin() + row + 1, takes.begin(), takes.end());
            } else {
                _expanded.remove(id);
            }
        }
        rebuildIndex();
    }
}

void
PhotoLibraryModel::startBackgroundScan()
{
    if (!_catalog || !_renderer.backgroundEnabled()) {
        return;
    }
    _scanActive = true;
    _scanCursor = 0;
    _scanUnread = 0;
    _scanCountCursor = 0;
    _scanCounted = false;
    scheduleScan(0);
}

void
PhotoLibraryModel::stopBackgroundScan()
{
    _scanActive = false;
    _scanUnread = 0;
    _scanCounted = true;
    _renderer.clearBackground();
    updateBackgroundCount();
}

int
PhotoLibraryModel::backgroundRemaining() const
{
    const std::int64_t remaining = std::max<std::int64_t>(0, _scanUnread) + _renderer.backgroundQueued() + (_renderer.backgroundActive() ? 1 : 0)
        + static_cast<std::int64_t>(_regenerations.size());

    return static_cast<int>(std::min<std::int64_t>(remaining, std::numeric_limits<int>::max()));
}

void
PhotoLibraryModel::setBackgroundThumbnailsEnabled(bool enabled)
{
    if (enabled) {
        _thumbnailWorkSuppressed = false;
    }
    _backgroundWanted = enabled;
    applyBackgroundThumbnails();
}

void
PhotoLibraryModel::setExportRunning(bool running)
{
    _exportRunning = running;
    applyBackgroundThumbnails();
}

void
PhotoLibraryModel::applyBackgroundThumbnails()
{
    const bool enabled = _backgroundWanted && !_exportRunning;
    if (enabled == _renderer.backgroundEnabled()) {
        return;
    }
    _renderer.setBackgroundEnabled(enabled);
    if (enabled) {
        startBackgroundScan();
    } else {
        stopBackgroundScan();
    }
}

void
PhotoLibraryModel::regenerateThumbnails(const std::vector<int>& rows, const std::function<bool(int)>& visible)
{
    if (!_catalog) {
        return;
    }
    _thumbnailWorkSuppressed = false;
    for (const int rowIndex : rows) {
        if (rowIndex < 0 || rowIndex >= static_cast<int>(_rows.size())) {
            continue;
        }
        if (_rows[rowIndex].takeId < 0 && _rows[rowIndex].takeCount <= 0) {
            continue;
        }
        Regeneration regeneration;
        regeneration.imageId = _rows[rowIndex].imageId;
        regeneration.takeId = _rows[rowIndex].takeId;
        regeneration.shown = visible(rowIndex);
        _regenerations.push_back(regeneration);
    }
    if (!_regenerations.empty()) {
        scheduleScan(0);
    }
    updateBackgroundCount();
}

// Drops the thumbnails of the next batch of regenerations in one transaction. Once the last batch
// has landed the scan starts over, which queues every dropped take the user cannot see.
std::string
PhotoLibraryModel::applyRegenerations()
{
    const std::size_t count = std::min<std::size_t>(_regenerations.size(), kScanBatch);
    std::vector<std::pair<std::int64_t, std::int64_t>> drops;
    drops.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        drops.emplace_back(_regenerations[i].imageId, std::max<std::int64_t>(0, _regenerations[i].takeId));
    }
    const std::string error = _catalog->dropTakeThumbnails(drops);
    if (error == PhotoCatalog::busyError()) {
        return error;
    }
    const std::vector<Regeneration> batch(_regenerations.begin(), _regenerations.begin() + count);
    _regenerations.erase(_regenerations.begin(), _regenerations.begin() + count);
    if (!error.empty()) {
        // Earlier batches' drops are committed and nothing else queues those takes again.
        if (_regenerations.empty() && _regenerationDropped) {
            _regenerationDropped = false;
            startBackgroundScan();
        }

        return error;
    }
    _regenerationDropped = true;
    const QVector<int> roles({ ThumbnailErrorRole, Qt::ToolTipRole, Qt::DecorationRole, ThumbnailRole });
    for (const Regeneration& regeneration : batch) {
        int row = -1;
        if (regeneration.takeId >= 0) {
            _rendered.remove(regeneration.takeId);
            _renderErrors.remove(regeneration.takeId);
            _retryableRenderErrors.remove(regeneration.takeId);
            row = rowOfTake(regeneration.takeId);
        } else {
            dropRendered(regeneration.imageId);
            row = rowOfImage(regeneration.imageId);
        }
        if (row >= 0) {
            Q_EMIT dataChanged(index(row), index(row), roles);
        }
        // An image that lost its takes since it was listed has nothing to render; asking would
        // put a "no such take" error on its plain tile.
        if (regeneration.shown && row >= 0 && (regeneration.takeId >= 0 || _rows[row].takeCount > 0)) {
            _renderer.request(regeneration.imageId, regeneration.takeId >= 0 ? regeneration.takeId : PhotoThumbnailRenderer::kDefaultTake);
        }
    }
    if (_regenerations.empty()) {
        _regenerationDropped = false;
        startBackgroundScan();
    }

    return std::string();
}

// Queues, as background work, the takes of the next batch of images whose takes changed that have
// no stored thumbnail, such as a take just saved. Tiles on screen ask for their own render when
// they repaint.
std::string
PhotoLibraryModel::requestChangedTakes()
{
    if (!_renderer.backgroundEnabled()) {
        _takesChangedImages.clear();

        return std::string();
    }
    for (int handled = 0; handled < kScanBatch && !_takesChangedImages.empty(); ++handled) {
        const std::int64_t imageId = *_takesChangedImages.begin();
        std::vector<PhotoCatalog::TakeThumbnailWork> work;
        const std::string error = _catalog->imageTakesNeedingThumbnail(imageId, &work);
        if (error == PhotoCatalog::busyError()) {
            return error;
        }
        _takesChangedImages.erase(_takesChangedImages.begin());
        if (!error.empty()) {
            _lastError = QString::fromStdString(error);
            continue;
        }
        for (const PhotoCatalog::TakeThumbnailWork& take : work) {
            _renderer.requestBackground(imageId, take.takeId);
        }
    }

    return std::string();
}

void
PhotoLibraryModel::scheduleScan(int delayMs)
{
    if (!_scanTimer.isActive() || _scanTimer.remainingTime() > delayMs) {
        _scanTimer.start(delayMs);
    }
}

void
PhotoLibraryModel::resumeScan()
{
    if (_scanActive || !_regenerations.empty() || !_takesChangedImages.empty()) {
        scheduleScan(0);
    }
}

void
PhotoLibraryModel::scanTick()
{
    // A catalog call here would interrupt the worker's preemptible read; resumeScan() comes back.
    if (!_catalog || _loading || _thumbnailReadsHeld) {
        return;
    }
    std::string error;
    if (!_regenerations.empty()) {
        error = applyRegenerations();
    }
    if (error.empty() && !_takesChangedImages.empty()) {
        error = requestChangedTakes();
    }
    if (error == PhotoCatalog::busyError()) {
        scheduleScan(kScanBusyRetryMs);
        updateBackgroundCount();

        return;
    }
    if (!error.empty()) {
        _lastError = QString::fromStdString(error);
    }
    if (!_regenerations.empty() || !_takesChangedImages.empty()) {
        updateBackgroundCount();
        scheduleScan(kScanTickMs);

        return;
    }
    if (!_scanActive) {
        updateBackgroundCount();

        return;
    }
    if (!_scanCounted) {
        std::int64_t counted = 0;
        std::int64_t last = _scanCountCursor;
        error = _catalog->countTakesNeedingThumbnail(_scanCountCursor, kScanCountWindow, &counted, &last, &_scanCounted);
        if (error == PhotoCatalog::busyError()) {
            scheduleScan(kScanBusyRetryMs);

            return;
        }
        if (!error.empty()) {
            _lastError = QString::fromStdString(error);
            _scanCounted = true;
        }
        _scanUnread += counted;
        _scanCountCursor = last;
    }
    // The renders it completes bring the scan back sooner, through the renderer's signals.
    if (_renderer.backgroundQueued() >= kScanHighWater) {
        updateBackgroundCount();
        scheduleScan(_scanCounted ? kScanBusyRetryMs : kScanTickMs);

        return;
    }
    std::vector<PhotoCatalog::TakeThumbnailWork> batch;
    error = _catalog->takesNeedingThumbnail(_scanCursor, kScanBatch, &batch);
    if (error == PhotoCatalog::busyError()) {
        scheduleScan(kScanBusyRetryMs);

        return;
    }
    if (!error.empty() || batch.empty()) {
        if (!error.empty()) {
            _lastError = QString::fromStdString(error);
        }
        _scanActive = false;
        _scanUnread = 0;
        _scanCounted = true;
        updateBackgroundCount();

        return;
    }
    std::int64_t queuedCounted = 0;
    for (const PhotoCatalog::TakeThumbnailWork& work : batch) {
        _renderer.requestBackground(work.imageId, work.takeId);
        _scanCursor = work.takeId;
        if (work.takeId <= _scanCountCursor) {
            ++queuedCounted;
        }
    }
    _scanUnread = std::max<std::int64_t>(0, _scanUnread - queuedCounted);
    updateBackgroundCount();
    scheduleScan(kScanTickMs);
}

void
PhotoLibraryModel::updateBackgroundCount()
{
    const int remaining = backgroundRemaining();
    if (remaining != _backgroundReported) {
        _backgroundReported = remaining;
        Q_EMIT backgroundChanged();
    }
    updateThumbnailWork();
}

int
PhotoLibraryModel::thumbnailWorkTotal() const
{
    const std::int64_t left = static_cast<std::int64_t>(_renderer.pendingCount()) + std::max<std::int64_t>(0, _scanUnread)
        + static_cast<std::int64_t>(_regenerations.size());

    return static_cast<int>(std::min<std::int64_t>(_thumbnailWorkDone + left, std::numeric_limits<int>::max()));
}

QString
PhotoLibraryModel::thumbnailWorkMessage() const
{
    return describeThumbnailWork(_thumbnailWorkDone, thumbnailWorkTotal(), _renderer.jobRendering(), _renderer.workerStopped());
}

QString
PhotoLibraryModel::describeThumbnailWork(int done, int total, bool rendering, bool paused)
{
    done = std::max(0, done);
    if (!rendering) {
        return tr("%1 of %2 thumbnails").arg(done).arg(std::max(done, total));
    }
    const int current = done + 1;
    const int shownTotal = std::max(current, total);
    if (paused) {
        return tr("Rendering %1 of %2 thumbnails, paused while the viewer renders").arg(current).arg(shownTotal);
    }

    return tr("Rendering %1 of %2 thumbnails").arg(current).arg(shownTotal);
}

void
PhotoLibraryModel::countThumbnailWorkDone()
{
    if (_thumbnailWorkActive) {
        ++_thumbnailWorkDone;
    }
}

void
PhotoLibraryModel::updateThumbnailWork()
{
    // After a cancel the worker can take a while to exit, and that is not work to show.
    const bool active = !_thumbnailWorkSuppressed && (_renderer.workerRunning() || _renderer.pendingCount() > 0 || backgroundRemaining() > 0);
    if (!active) {
        _thumbnailWorkDone = 0;
    }
    const int total = active ? thumbnailWorkTotal() : 0;
    const QString message = active ? thumbnailWorkMessage() : QString();
    if (active == _thumbnailWorkActive && total == _thumbnailWorkTotalReported && _thumbnailWorkDone == _thumbnailWorkDoneReported
        && message == _thumbnailWorkMessageReported) {
        return;
    }
    _thumbnailWorkActive = active;
    _thumbnailWorkTotalReported = total;
    _thumbnailWorkDoneReported = _thumbnailWorkDone;
    _thumbnailWorkMessageReported = message;
    Q_EMIT thumbnailWorkChanged();
}

void
PhotoLibraryModel::cancelThumbnailWork()
{
    _thumbnailWorkSuppressed = true;
    _backgroundWanted = false;
    applyBackgroundThumbnails();
    _regenerations.clear();
    _regenerationDropped = false;
    _takesChangedImages.clear();
    _renderer.cancelAll();
    _thumbnailWorkDone = 0;
    updateBackgroundCount();
}

void
PhotoLibraryModel::setStackExpanded(std::int64_t imageId, bool expanded)
{
    const int row = rowOfImage(imageId);
    if (row < 0 || expanded == _expanded.contains(imageId)) {
        return;
    }
    if (expanded) {
        if (_rows[row].takeCount <= 0) {
            return;
        }
        _expanded.insert(imageId);
        insertTakeRows(row, takeRowsOf(_rows[row]));
    } else {
        _expanded.remove(imageId);
        removeTakeRows(row);
    }
}

void
PhotoLibraryModel::syncStack(std::int64_t imageId)
{
    const int row = rowOfImage(imageId);
    if (row < 0 || !_expanded.contains(imageId)) {
        return;
    }
    const std::vector<Row> takes = _rows[row].takeCount > 0 ? takeRowsOf(_rows[row]) : std::vector<Row>();
    const int shown = takeRowCountAfter(row);
    bool sameTakes = !takes.empty() && static_cast<int>(takes.size()) == shown;
    for (int i = 0; sameTakes && i < shown; ++i) {
        sameTakes = _rows[row + 1 + i].takeId == takes[i].takeId;
    }
    if (sameTakes) {
        // Removing and inserting the rows would drop them from the view's selection and current
        // index, so a version bump would leave nothing for Open Take or a double-click to act on.
        std::copy(takes.begin(), takes.end(), _rows.begin() + row + 1);
        Q_EMIT dataChanged(index(row + 1), index(row + shown));
        return;
    }
    removeTakeRows(row);
    if (_rows[row].takeCount > 0) {
        insertTakeRows(row, takes);
    } else {
        _expanded.remove(imageId);
    }
}

bool
PhotoLibraryModel::touchesScope(const PhotoCatalog::Change& change)
{
    if (_scope.kind != PhotoCatalog::QueryScope::Kind::eCollection) {
        return false;
    }
    for (std::int64_t id : change.ids) {
        if (id == _scope.id || _scopeCollections.contains(id)) {
            return true;
        }
    }
    // Membership edits never move a collection, so only a created or moved one can newly fall
    // inside the shown set.
    if (!(change.fields & PhotoCatalog::eFieldCollections)) {
        return false;
    }
    for (std::int64_t id : change.ids) {
        std::vector<std::int64_t> ancestors;
        bool found = false;
        const std::string error = _catalog->collectionAncestors(id, &ancestors, &found);
        if (!error.empty() || std::find(ancestors.begin(), ancestors.end(), _scope.id) != ancestors.end()) {
            return true;
        }
    }
    return false;
}

void
PhotoLibraryModel::applyChange(const PhotoCatalog::Change& change)
{
    if (_catalog && change.kind == PhotoCatalog::ItemKind::eCollection) {
        // While a load runs the collections it will cover are not known yet, so any edit to
        // the collections reruns it.
        const bool showingCollection = _scope.kind == PhotoCatalog::QueryScope::Kind::eCollection;
        if (showingCollection && (_loading || touchesScope(change))) {
            load();
        }
        return;
    }
    if (!_catalog || !(change.fields & kDisplayedFields)) {
        return;
    }
    if (change.kind == PhotoCatalog::ItemKind::eImage && (change.fields & PhotoCatalog::eFieldTakes)) {
        _takesChangedImages.insert(change.ids.begin(), change.ids.end());
        scheduleScan(0);
    }
    if (_loading) {
        _changesDuringLoad.push_back(change);
        return;
    }
    QVector<int> roles;
    if (change.fields & PhotoCatalog::eFieldRating) {
        roles << RatingRole;
    }
    if (change.fields & PhotoCatalog::eFieldPick) {
        roles << PickRole;
    }
    if (change.fields & PhotoCatalog::eFieldLabel) {
        roles << LabelRole;
    }
    if (change.fields & PhotoCatalog::eFieldSidecarState) {
        roles << SidecarNewerRole;
    }
    if (change.fields & PhotoCatalog::eFieldTakes) {
        roles << TakeCountRole << Qt::DecorationRole << ThumbnailRole << ThumbnailErrorRole << Qt::ToolTipRole;
    }

    if (change.kind == PhotoCatalog::ItemKind::eImage) {
        for (std::int64_t id : change.ids) {
            const int row = rowOfImage(id);
            if (row < 0) {
                continue;
            }
            PhotoCatalog::ImageRow fresh;
            bool found = false;
            const std::string error = _catalog->imageRow(id, &fresh, &found);
            if (!error.empty() || !found) {
                _lastError = QString::fromStdString(error);
                continue;
            }
            Row updated = makeImageRow(fresh);
            updated.folderIndex = _rows[row].folderIndex;
            _rows[row] = updated;
            if (change.fields & PhotoCatalog::eFieldTakes) {
                dropRendered(id);
                syncStack(id);
            }
            const QModelIndex index = this->index(row);
            Q_EMIT dataChanged(index, index, roles);
        }
        return;
    }

    std::map<std::int64_t, std::vector<PhotoCatalog::TakeRow>> takesByImage;
    for (std::int64_t id : change.ids) {
        const int row = rowOfTake(id);
        if (row < 0) {
            continue;
        }
        const std::int64_t imageId = _rows[row].imageId;
        auto it = takesByImage.find(imageId);
        if (it == takesByImage.end()) {
            it = takesByImage.emplace(imageId, std::vector<PhotoCatalog::TakeRow>()).first;
            const std::string error = _catalog->takesOfImage(imageId, &it->second);
            if (!error.empty()) {
                _lastError = QString::fromStdString(error);
            }
        }
        for (const PhotoCatalog::TakeRow& take : it->second) {
            if (take.id == id) {
                Row& target = _rows[row];
                target.rating = take.rating;
                target.pick = take.pick;
                target.label = static_cast<int>(take.label);
                const QModelIndex index = this->index(row);
                Q_EMIT dataChanged(index, index, roles);
                break;
            }
        }
    }
}

int
PhotoLibraryModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(_rows.size());
}

QHash<int, QByteArray>
PhotoLibraryModel::roleNames() const
{
    QHash<int, QByteArray> names = QAbstractListModel::roleNames();
    names[ImageIdRole] = "imageId";
    names[TakeIdRole] = "takeId";
    names[FileNameRole] = "fileName";
    names[PathRole] = "path";
    names[ThumbnailRole] = "thumbnail";
    names[RatingRole] = "rating";
    names[PickRole] = "pick";
    names[LabelRole] = "label";
    names[MissingRole] = "missing";
    names[SidecarNewerRole] = "sidecarNewer";
    names[TakeCountRole] = "takeCount";
    names[ThumbnailErrorRole] = "thumbnailError";
    names[TakeNameRole] = "takeName";
    names[TakeVersionRole] = "takeVersion";
    return names;
}

Qt::ItemFlags
PhotoLibraryModel::flags(const QModelIndex& index) const
{
    Qt::ItemFlags f = QAbstractListModel::flags(index);
    if (index.isValid()) {
        f |= Qt::ItemIsDragEnabled;
    }
    return f;
}

QString
PhotoLibraryModel::imageIdsMimeType()
{
    return QStringLiteral("application/x-natron-photo-image-ids");
}

std::vector<std::int64_t>
PhotoLibraryModel::imageIdsFromMime(const QMimeData* data)
{
    std::vector<std::int64_t> ids;
    if (!data || !data->hasFormat(imageIdsMimeType())) {
        return ids;
    }
    QDataStream stream(data->data(imageIdsMimeType()));
    QList<qlonglong> list;
    stream >> list;
    for (qlonglong id : list) {
        ids.push_back(id);
    }
    return ids;
}

QStringList
PhotoLibraryModel::mimeTypes() const
{
    return QStringList { imageIdsMimeType() };
}

QMimeData*
PhotoLibraryModel::mimeData(const QModelIndexList& indexes) const
{
    QList<qlonglong> ids;
    QSet<qlonglong> seen;
    for (const QModelIndex& index : indexes) {
        if (!index.isValid() || index.row() >= static_cast<int>(_rows.size())) {
            continue;
        }
        const qlonglong id = _rows[index.row()].imageId;
        if (!seen.contains(id)) {
            seen.insert(id);
            ids.push_back(id);
        }
    }
    if (ids.isEmpty()) {
        return nullptr;
    }
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream << ids;
    QMimeData* data = new QMimeData();
    data->setData(imageIdsMimeType(), bytes);
    return data;
}

Qt::DropActions
PhotoLibraryModel::supportedDragActions() const
{
    return Qt::CopyAction;
}

QVariant
PhotoLibraryModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(_rows.size())) {
        return QVariant();
    }
    const Row& row = _rows[index.row()];
    switch (role) {
    case Qt::DisplayRole:
    case FileNameRole:
        return row.fileName;
    case Qt::ToolTipRole: {
        const QString path = joinPath(_folders[row.folderIndex], row.fileName);
        const auto failure = _renderErrors.constFind(renderKey(row));
        return failure == _renderErrors.constEnd() ? path : path + QLatin1Char('\n') + *failure;
    }
    case PathRole:
        return joinPath(_folders[row.folderIndex], row.fileName);
    case ThumbnailErrorRole:
        return _renderErrors.value(renderKey(row));
    case Qt::DecorationRole:
    case ThumbnailRole: {
        if (row.takeId >= 0 || row.takeCount > 0) {
            const auto rendered = _rendered.constFind(renderKey(row));
            if (rendered != _rendered.constEnd()) {
                return *rendered;
            }
            requestRendered(row);
        }
        const auto it = _thumbnails.constFind(row.imageId);
        if (it != _thumbnails.constEnd()) {
            return *it;
        }
        queueThumbnail(row.imageId);
        return _placeholder;
    }
    case ImageIdRole:
        return QVariant::fromValue<qlonglong>(row.imageId);
    case TakeIdRole:
        return QVariant::fromValue<qlonglong>(row.takeId);
    case RatingRole:
        return row.rating;
    case PickRole:
        return row.pick;
    case LabelRole:
        return row.label;
    case MissingRole:
        return row.missing;
    case SidecarNewerRole:
        return row.sidecarNewer;
    case TakeCountRole:
        return row.takeCount;
    case TakeNameRole:
        return row.takeName;
    case TakeVersionRole:
        return row.takeVersion;
    default:
        return QVariant();
    }
}

void
PhotoLibraryModel::queueThumbnail(std::int64_t imageId) const
{
    if (_failed.contains(imageId) || _requested.contains(imageId) || _inFlight.contains(imageId)) {
        return;
    }
    _requested.insert(imageId);
    ++_requestedCount;
    _queue.push_back(imageId);
    if (static_cast<int>(_queue.size()) > kMaxQueuedThumbnails) {
        _requested.remove(_queue.front());
        _queue.pop_front();
    }
    scheduleThumbnailQueue();
}

void
PhotoLibraryModel::scheduleThumbnailQueue() const
{
    if (_queueScheduled) {
        return;
    }
    _queueScheduled = true;
    QTimer::singleShot(0, mutableThis(), [this]() {
        _queueScheduled = false;
        mutableThis()->processThumbnailQueue();
    });
}

void
PhotoLibraryModel::processThumbnailQueue()
{
    const int maxInFlight = _pool->maxThreadCount() * 2;
    int catalogHits = 0;
    while (!_queue.empty() && static_cast<int>(_inFlight.size()) < maxInFlight) {
        if (catalogHits >= kCatalogHitsPerTick) {
            scheduleThumbnailQueue();
            break;
        }
        const std::int64_t imageId = _queue.back();
        _queue.pop_back();
        _requested.remove(imageId);
        const int rowIndex = rowOfImage(imageId);
        if (rowIndex < 0 || _thumbnails.contains(imageId)) {
            continue;
        }
        const Row& row = _rows[rowIndex];
        const QString key = sourceKeyFor(row.mtime, true);
        const QString imageKey = sourceKeyFor(row.mtime, false);
        if (_catalog && (_loading || _thumbnailReadsHeld)) {
            // Reading the catalog now would interrupt the listing query, and the reset that
            // follows it drops this queue anyway. The owner's background reads restart the
            // same way, so they hold this back too.
            _requested.insert(imageId);
            _queue.push_back(imageId);
            break;
        }
        if (_catalog && !_cacheUnusable.contains(imageId)) {
            PhotoCatalog::ThumbnailData stored;
            bool found = false;
            ++catalogHits;
            const std::string readError = _catalog->thumbnail(imageId, 0, PhotoThumbnailRenderer::kLongEdge, &stored, &found);
            if (readError == PhotoCatalog::busyError()) {
                // An import or rescan holds the catalog; the owner's refresh() after it requeues.
                _requested.insert(imageId);
                _queue.push_back(imageId);
                break;
            }
            if (readError.empty() && found && (QString::fromStdString(stored.sourceKey) == key || QString::fromStdString(stored.sourceKey) == imageKey)) {
                class CachedDecodeTask : public QRunnable {
                public:
                    CachedDecodeTask(PhotoLibraryModel* model, std::int64_t imageId, std::uint64_t generation, std::string bytes)
                        : _model(model)
                        , _imageId(imageId)
                        , _generation(generation)
                        , _bytes(std::move(bytes))
                    {
                    }

                    void run() override
                    {
                        QImage image;
                        if (!image.loadFromData(reinterpret_cast<const uchar*>(_bytes.data()), static_cast<int>(_bytes.size()))) {
                            image = QImage();
                        }
                        PhotoLibraryModel* model = _model;
                        const std::int64_t imageId = _imageId;
                        const std::uint64_t generation = _generation;
                        QMetaObject::invokeMethod(model, [model, imageId, generation, image]() { model->onCachedDecoded(imageId, generation, image); }, Qt::QueuedConnection);
                    }

                private:
                    PhotoLibraryModel* _model;
                    std::int64_t _imageId;
                    std::uint64_t _generation;
                    std::string _bytes;
                };

                _inFlight.insert(imageId);
                _pool->start(new CachedDecodeTask(this, imageId, _generation, std::move(stored.bytes)));
                continue;
            }
        }
        if (row.missing) {
            _failed.insert(imageId);
            continue;
        }

        class DecodeTask : public QRunnable {
        public:
            DecodeTask(PhotoLibraryModel* model, std::int64_t imageId, std::uint64_t generation, std::string path, std::int64_t mtime)
                : _model(model)
                , _imageId(imageId)
                , _generation(generation)
                , _path(std::move(path))
                , _mtime(mtime)
            {
            }

            void run() override
            {
                bool fromEmbedded = true;
                QImage image = PhotoMetadata::previewImage(_path, PhotoThumbnailRenderer::kLongEdge, &fromEmbedded);
                QByteArray jpeg;
                if (!image.isNull()) {
                    if (std::max(image.width(), image.height()) > PhotoThumbnailRenderer::kLongEdge) {
                        image = image.scaled(PhotoThumbnailRenderer::kLongEdge, PhotoThumbnailRenderer::kLongEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                    }
                    QBuffer buffer(&jpeg);
                    buffer.open(QIODevice::WriteOnly);
                    if (!image.save(&buffer, "JPEG", 90)) {
                        jpeg.clear();
                    }
                }
                PhotoLibraryModel* model = _model;
                const std::int64_t imageId = _imageId;
                const std::uint64_t generation = _generation;
                const QString key = sourceKeyFor(_mtime, fromEmbedded);
                QMetaObject::invokeMethod(model, [model, imageId, generation, image, jpeg, key]() { model->onDecoded(imageId, generation, image, jpeg, key); }, Qt::QueuedConnection);
            }

        private:
            PhotoLibraryModel* _model;
            std::int64_t _imageId;
            std::uint64_t _generation;
            std::string _path;
            std::int64_t _mtime;
        };

        _inFlight.insert(imageId);
        ++_decodeCount;
        _pool->start(new DecodeTask(this, imageId, _generation, joinPath(_folders[row.folderIndex], row.fileName).toStdString(), row.mtime));
    }
}

void
PhotoLibraryModel::onCachedDecoded(std::int64_t imageId, std::uint64_t generation, const QImage& image)
{
    if (generation != _generation) {
        return;
    }
    _inFlight.remove(imageId);
    if (image.isNull()) {
        _cacheUnusable.insert(imageId);
        queueThumbnail(imageId);
    } else {
        thumbnailReady(imageId, QPixmap::fromImage(image));
    }
    scheduleThumbnailQueue();
}

void
PhotoLibraryModel::onDecoded(std::int64_t imageId, std::uint64_t generation, const QImage& image, const QByteArray& jpeg, const QString& sourceKey)
{
    if (generation != _generation) {
        return;
    }
    _inFlight.remove(imageId);
    if (image.isNull() || jpeg.isEmpty()) {
        _failed.insert(imageId);
    } else {
        if (_catalog) {
            const std::string error = _catalog->storeThumbnail(imageId, 0, PhotoThumbnailRenderer::kLongEdge, sourceKey.toStdString(), std::string(jpeg.constData(), static_cast<size_t>(jpeg.size())));
            if (error.empty()) {
                _cacheUnusable.remove(imageId);
            } else if (error != PhotoCatalog::busyError()) {
                _lastError = QString::fromStdString(error);
            }
        }
        thumbnailReady(imageId, QPixmap::fromImage(image));
    }
    scheduleThumbnailQueue();
}

void
PhotoLibraryModel::requestRendered(const Row& row) const
{
    if (_thumbnailWorkSuppressed || _renderErrors.contains(renderKey(row))) {
        return;
    }
    mutableThis()->_renderer.request(row.imageId, row.takeId >= 0 ? row.takeId : PhotoThumbnailRenderer::kDefaultTake);
}

void
PhotoLibraryModel::onRenderedBytes(std::int64_t imageId, std::int64_t requestedTakeId, const QByteArray& jpeg)
{
    const std::int64_t key = requestedTakeId >= 0 ? requestedTakeId : -imageId;
    _retryableRenderErrors.remove(key);
    if (_renderErrors.remove(key)) {
        emitRenderedChanged(key, imageId, QVector<int>({ ThumbnailErrorRole, Qt::ToolTipRole }));
    }

    class RenderedDecodeTask : public QRunnable {
    public:
        RenderedDecodeTask(PhotoLibraryModel* model, std::uint64_t generation, std::int64_t key, std::int64_t imageId, QByteArray jpeg)
            : _model(model)
            , _generation(generation)
            , _key(key)
            , _imageId(imageId)
            , _jpeg(std::move(jpeg))
        {
        }

        void run() override
        {
            QImage image;
            if (!image.loadFromData(_jpeg)) {
                image = QImage();
            }
            PhotoLibraryModel* model = _model;
            const std::uint64_t generation = _generation;
            const std::int64_t key = _key;
            const std::int64_t imageId = _imageId;
            QMetaObject::invokeMethod(model, [model, generation, key, imageId, image]() { model->onRenderedDecoded(generation, key, imageId, image); }, Qt::QueuedConnection);
        }

    private:
        PhotoLibraryModel* _model;
        std::uint64_t _generation;
        std::int64_t _key;
        std::int64_t _imageId;
        QByteArray _jpeg;
    };

    _pool->start(new RenderedDecodeTask(this, _generation, key, imageId, jpeg));
}

void
PhotoLibraryModel::onRenderedDecoded(std::uint64_t generation, std::int64_t key, std::int64_t imageId, const QImage& image)
{
    if (generation != _generation) {
        return;
    }
    if (image.isNull()) {
        // The same bytes come back from the catalog on every request, so asking again would never end.
        onRenderFailed(imageId, key >= 0 ? key : PhotoThumbnailRenderer::kDefaultTake, tr("The rendered thumbnail cannot be read"), false);

        return;
    }
    _renderedOrder.erase(std::remove(_renderedOrder.begin(), _renderedOrder.end(), key), _renderedOrder.end());
    _rendered.insert(key, QPixmap::fromImage(image));
    _renderedOrder.push_back(key);
    while (static_cast<int>(_renderedOrder.size()) > kMaxCachedThumbnails) {
        _rendered.remove(_renderedOrder.front());
        _renderedOrder.pop_front();
    }
    ++_loadedCount;
    emitRenderedChanged(key, imageId, QVector<int>({ Qt::DecorationRole, ThumbnailRole }));
}

void
PhotoLibraryModel::onRenderFailed(std::int64_t imageId, std::int64_t requestedTakeId, const QString& error, bool retryable)
{
    const std::int64_t key = requestedTakeId >= 0 ? requestedTakeId : -imageId;
    if (retryable) {
        _retryableRenderErrors.insert(key, imageId);
        if (!_renderRetryTimer.isActive()) {
            _renderRetryTimer.start();
        }
    } else {
        _retryableRenderErrors.remove(key);
    }
    if (_renderErrors.value(key) == error) {
        return;
    }
    _renderErrors.insert(key, error);
    emitRenderedChanged(key, imageId, QVector<int>({ ThumbnailErrorRole, Qt::ToolTipRole }));
}

// Forgetting the error lets the next paint of the row ask the renderer again, which by now may start a child.
void
PhotoLibraryModel::expireRetryableErrors()
{
    const QHash<std::int64_t, std::int64_t> expired = _retryableRenderErrors;
    _retryableRenderErrors.clear();
    for (auto it = expired.constBegin(); it != expired.constEnd(); ++it) {
        _renderErrors.remove(it.key());
        emitRenderedChanged(it.key(), it.value(), QVector<int>({ ThumbnailErrorRole, Qt::ToolTipRole, Qt::DecorationRole, ThumbnailRole }));
    }
}

void
PhotoLibraryModel::emitRenderedChanged(std::int64_t key, std::int64_t imageId, const QVector<int>& roles)
{
    const int row = key >= 0 ? rowOfTake(key) : rowOfImage(imageId);
    if (row >= 0) {
        Q_EMIT dataChanged(index(row), index(row), roles);
    }
}

void
PhotoLibraryModel::dropRendered(std::int64_t imageId)
{
    _rendered.remove(-imageId);
    _renderErrors.remove(-imageId);
    _retryableRenderErrors.remove(-imageId);
    for (const Row& row : _rows) {
        if (row.imageId == imageId && row.takeId >= 0) {
            _rendered.remove(row.takeId);
            _renderErrors.remove(row.takeId);
            _retryableRenderErrors.remove(row.takeId);
        }
    }
}

void
PhotoLibraryModel::thumbnailReady(std::int64_t imageId, const QPixmap& pixmap)
{
    rememberThumbnail(imageId, pixmap);
    ++_loadedCount;
    emitThumbnailChanged(imageId);
}

void
PhotoLibraryModel::rememberThumbnail(std::int64_t imageId, const QPixmap& pixmap)
{
    _thumbnails.insert(imageId, pixmap);
    _thumbnailOrder.push_back(imageId);
    while (static_cast<int>(_thumbnailOrder.size()) > kMaxCachedThumbnails) {
        _thumbnails.remove(_thumbnailOrder.front());
        _thumbnailOrder.pop_front();
    }
}

void
PhotoLibraryModel::emitThumbnailChanged(std::int64_t imageId)
{
    const int row = rowOfImage(imageId);
    if (row < 0) {
        return;
    }
    const QVector<int> roles = { Qt::DecorationRole, ThumbnailRole };
    Q_EMIT dataChanged(index(row), index(row + takeRowCountAfter(row)), roles);
}

NATRON_NAMESPACE_EXIT
