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

#ifndef Gui_PhotoLibraryModel_h
#define Gui_PhotoLibraryModel_h

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <QtCore/QAbstractListModel>
#include <QtCore/QByteArray>
#include <QtCore/QFutureWatcher>
#include <QtCore/QHash>
#include <QtCore/QMimeData>
#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtGui/QImage>
#include <QtGui/QPixmap>

#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoThumbnailRenderer.h"
#include "Gui/PhotoCatalogSubscription.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The open catalog's images as a list: one row per image, followed by one row per take
 * while the image's stack is expanded. The listing query and the building of its rows run on a
 * worker under PhotoCatalog::PreemptibleReads, so the GUI thread never waits on them and its own
 * catalog calls cut in ahead of them; the rows already shown stay until the result arrives and
 * replaces them in one model reset. A load asked for while one runs cancels it, and only the
 * latest load's result is applied. Everything else, and every other catalog call the model
 * makes, runs on the GUI thread, apart from decoding preview files and stored thumbnails.
 *
 * Thumbnails load lazily: asking for the decoration of a row without one returns a placeholder and
 * queues a load, newest request first. A load reads the catalog's thumbnail table, and on a miss
 * decodes the file's embedded preview on a small worker pool and stores the result back. A take
 * row shows its image's thumbnail until its take is rendered. An image with takes, and every take
 * row, asks the PhotoThumbnailRenderer for the take rendered through its graph (an image row for
 * its main take) and shows it once it arrives; one that cannot be rendered keeps the embedded
 * thumbnail and reports the error through ThumbnailErrorRole and its tooltip. A row whose error
 * was the renderer failing to start is asked for again after PhotoThumbnailRenderer::kStartRetryMs;
 * any other error stands until the row's takes change.
 *
 * The catalog must outlive the model, or be detached with setCatalog(nullptr) first, which
 * cancels and waits for a running load. The model follows the catalog's change notifications for
 * rating, pick, label, sidecar state and takes, and reloads when a change touches the collection
 * it shows or one nested in it; imports and rescans do not notify, so the owner calls refresh()
 * when they finish.
 *
 * Background thumbnails make their catalog calls on the GUI thread a bounded batch per event-loop
 * turn, none while a load runs or thumbnail reads are held, and stop reading the catalog while
 * the renderer already holds a few hundred background requests, so a large catalog is never
 * materialised in the queue at once.
 **/
class PhotoLibraryModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        ImageIdRole = Qt::UserRole + 1,
        TakeIdRole, ///< -1 on an image row
        FileNameRole,
        PathRole,
        ThumbnailRole, ///< the QPixmap DecorationRole returns, with the same laziness
        RatingRole,
        PickRole, ///< 1 picked, -1 rejected, 0 neither
        LabelRole, ///< a PhotoColorLabel value
        MissingRole,
        SidecarNewerRole,
        TakeCountRole, ///< takes of the image, on image and take rows alike
        TakeNameRole, ///< the take's own name, empty for the main take and on an image row
        ThumbnailErrorRole, ///< why the rendered thumbnail failed; empty when it did not
        TakeVersionRole, ///< the catalog's latest version of a take row (catalogTakeName); 0 on an image row
    };

    explicit PhotoLibraryModel(QObject* parent = nullptr);
    ~PhotoLibraryModel() override;

    /// Switches to another catalog (or none) and reloads. Stack expansion is forgotten.
    void setCatalog(PhotoCatalog* catalog);
    PhotoCatalog* catalog() const { return _catalog; }

    /// Folder 0 shows the whole catalog.
    void setFolderFilter(std::int64_t folderId, bool includeSubfolders);

    /// Where the listing looks (the sidebar's folder or collection) and what it must match; each
    /// reloads when it changes. A collection's contents, and a filter's matches, are evaluated
    /// on every load, not followed as images are edited, so a tile being culled stays put.
    void setScope(const PhotoCatalog::QueryScope& scope);
    const PhotoCatalog::QueryScope& scope() const { return _scope; }
    void setFilter(const PhotoFilter& filter);
    const PhotoFilter& filter() const { return _filter; }

    /// Keyword paths the last load's filter or smart collection named that the catalog lacks.
    const QStringList& unknownKeywords() const { return _unknownKeywords; }

    /// Reloads the listing from the catalog (a model reset once the worker is done). Expanded
    /// stacks stay expanded. While an import holds the catalog the current rows stay and the
    /// load is retried.
    void refresh();

    /// A load is waiting for the catalog to be released.
    bool loadPending() const { return _loadRetryTimer.isActive(); }

    /// A load is running, queued behind one or waiting to retry; the rows are the previous
    /// load's until loaded().
    bool isLoading() const { return _loading; }

    /// While held, thumbnail loads and the take renderer leave the catalog alone, as they do
    /// during a load, so the owner's own background reads are not interrupted by them over and over.
    void holdThumbnailReads(bool held);

    /// Walks the catalog's takes without a thumbnail from the first, queueing them as background
    /// renders. Does nothing without a catalog or while the option is off.
    void startBackgroundScan();

    /// Ends the scan and drops the background renders queued; take changes are still followed. The
    /// owner calls it once an import or rescan has the catalog and refresh() once it finishes.
    void stopBackgroundScan();

    /// On by default.
    void setBackgroundThumbnailsEnabled(bool enabled);
    bool backgroundThumbnailsEnabled() const { return _renderer.backgroundEnabled(); }

    /// While an export runs, background thumbnails stop as if the option were off and resume
    /// afterward: their process would otherwise decode full-resolution images next to the export's
    /// render process, competing with it for the cores and the memory.
    void setExportRunning(bool running);

    /// Thumbnails still to make in the background: the background renders waiting or under way,
    /// the takes the scan has not reached yet and the regenerations not yet applied.
    int backgroundRemaining() const;

    /// Whether thumbnails are being made: the renderer's child is alive, or visible or background
    /// work is waiting. Ends once the work is done and the child has exited on idle.
    bool thumbnailWorkActive() const { return _thumbnailWorkActive; }
    /// Thumbnails rendered or failed since the work became active.
    int thumbnailWorkDone() const { return _thumbnailWorkDone; }
    /// thumbnailWorkDone() plus the work known to be left.
    int thumbnailWorkTotal() const;
    /// What the thumbnail work is doing, for its progress task: describeThumbnailWork() of the
    /// current counts and of the renderer's job state.
    QString thumbnailWorkMessage() const;
    /// "Rendering <done + 1> of <total> thumbnails" while a job renders, with ", paused while the
    /// viewer renders" added while its child is stopped, else "<done> of <total> thumbnails".
    static QString describeThumbnailWork(int done, int total, bool rendering, bool paused);

    /// Stops every thumbnail render now, kills the renderer's child, forgets the queued work and
    /// turns background thumbnails off until setBackgroundThumbnailsEnabled(true). The saved
    /// preference is the owner's and is left alone. Until the user turns background thumbnails on
    /// again or regenerates thumbnails, no tile asks the renderer for anything either; tiles keep
    /// the preview or placeholder they have.
    void cancelThumbnailWork();

    /// Drops the stored thumbnails of the takes the rows show (an image row stands for all the takes of
    /// its image) and renders them again: the shown take of a row for which visible returns true as a
    /// visible request, the others through the background scan, which runs only while background
    /// thumbnails are on. Only records the rows; the drops land a batch per event-loop turn, each batch
    /// in one transaction, retried while the catalog is busy.
    void regenerateThumbnails(const std::vector<int>& rows, const std::function<bool(int)>& visible);

    /// Whether the scan has takes left to read from the catalog.
    bool backgroundScanActive() const { return _scanActive; }

    /// Shows or hides the take rows of an image that has takes; no effect on any other image.
    void setStackExpanded(std::int64_t imageId, bool expanded);
    bool isStackExpanded(std::int64_t imageId) const { return _expanded.contains(imageId); }

    /// -1 when the image is not listed.
    int rowOfImage(std::int64_t imageId) const;
    /// -1 when the take is not shown (its stack is collapsed or its image is not listed).
    int rowOfTake(std::int64_t takeId) const;

    /// The message of the last failed catalog read, empty when it succeeded.
    const QString& lastError() const { return _lastError; }

    /// Test hooks: thumbnails asked for and accepted, thumbnails that arrived (from the catalog
    /// table or a decode), and decodes started.
    int requestedThumbnailCount() const { return _requestedCount; }
    int loadedThumbnailCount() const { return _loadedCount; }
    int decodeCount() const { return _decodeCount; }

    PhotoThumbnailRenderer& thumbnailRenderer() { return _renderer; }

    /// The drag format: the image ids of the dragged tiles (a take tile gives its image), each
    /// once, as a list of qlonglong in a QDataStream.
    static QString imageIdsMimeType();
    static std::vector<std::int64_t> imageIdsFromMime(const QMimeData* data);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    QStringList mimeTypes() const override;
    QMimeData* mimeData(const QModelIndexList& indexes) const override;
    Qt::DropActions supportedDragActions() const override;

Q_SIGNALS:
    /// A load reached the catalog: the rows, or lastError(), are current.
    void loaded();

    /// isLoading() changed.
    void loadingChanged(bool loading);

    /// backgroundRemaining() changed.
    void backgroundChanged();

    /// thumbnailWorkActive(), thumbnailWorkDone(), thumbnailWorkTotal() or thumbnailWorkMessage() changed.
    void thumbnailWorkChanged();

private:
    struct Row {
        std::int64_t imageId = 0;
        std::int64_t takeId = -1;
        int folderIndex = 0;
        QString fileName;
        QString takeName;
        int takeVersion = 0;
        std::int64_t mtime = 0;
        int rating = 0;
        int pick = 0;
        int label = 0;
        int takeCount = 0;
        bool missing = false;
        bool sidecarNewer = false;
    };

    struct LoadResult {
        std::uint64_t generation = 0;
        QSet<std::int64_t> expanded;
        bool interrupted = false;
        std::string error;
        std::string takesError;
        std::vector<Row> rows;
        QStringList folders;
        QHash<QString, int> folderIndexByPath;
        QStringList unknownKeywords;
        QSet<std::int64_t> collections;
    };
    using LoadResultPtr = std::shared_ptr<LoadResult>;

    void load();
    void startLoad();
    void finishLoad(QFutureWatcher<LoadResultPtr>* watcher);
    void applyLoad(LoadResult& result);
    void reconcileStacks(const QSet<std::int64_t>& loadedExpanded);
    void stopLoad();
    void setLoading(bool loading);
    static LoadResultPtr runLoad(PhotoCatalog* catalog, const PhotoFilter& filter, const PhotoCatalog::QueryScope& scope,
                                 const QSet<std::int64_t>& expanded, const std::shared_ptr<std::atomic<bool>>& cancel, std::uint64_t generation);
    bool touchesScope(const PhotoCatalog::Change& change);
    static Row imageRowFrom(const PhotoCatalog::ImageRow& image, QStringList* folders, QHash<QString, int>* folderIndexByPath);
    Row makeImageRow(const PhotoCatalog::ImageRow& image);
    static Row makeTakeRow(const Row& image, const PhotoCatalog::TakeRow& take);
    std::vector<Row> takeRowsOf(const Row& image);
    void rebuildIndex();
    void insertTakeRows(int imageRow, const std::vector<Row>& takes);
    void removeTakeRows(int imageRow);
    void syncStack(std::int64_t imageId);
    int takeRowCountAfter(int imageRow) const;
    void applyChange(const PhotoCatalog::Change& change);
    void queueThumbnail(std::int64_t imageId) const;
    PhotoLibraryModel* mutableThis() const { return const_cast<PhotoLibraryModel*>(this); }
    void processThumbnailQueue();
    void scheduleThumbnailQueue() const;
    void thumbnailReady(std::int64_t imageId, const QPixmap& pixmap);
    void onDecoded(std::int64_t imageId, std::uint64_t generation, const QImage& image, const QByteArray& jpeg, const QString& sourceKey);
    void onCachedDecoded(std::int64_t imageId, std::uint64_t generation, const QImage& image);
    void emitThumbnailChanged(std::int64_t imageId);
    void rememberThumbnail(std::int64_t imageId, const QPixmap& pixmap);
    static std::int64_t renderKey(const Row& row) { return row.takeId >= 0 ? row.takeId : -row.imageId; }
    void requestRendered(const Row& row) const;
    void onRenderedBytes(std::int64_t imageId, std::int64_t requestedTakeId, const QByteArray& jpeg);
    void onRenderedDecoded(std::uint64_t generation, std::int64_t key, std::int64_t imageId, const QImage& image);
    void onRenderFailed(std::int64_t imageId, std::int64_t requestedTakeId, const QString& error, bool retryable);
    void expireRetryableErrors();
    void emitRenderedChanged(std::int64_t key, std::int64_t imageId, const QVector<int>& roles);
    void dropRendered(std::int64_t imageId);
    static QString sourceKeyFor(std::int64_t mtime, bool embedded = true);
    void scheduleScan(int delayMs);
    void resumeScan();
    void applyBackgroundThumbnails();
    void scanTick();
    std::string applyRegenerations();
    std::string requestChangedTakes();
    void updateBackgroundCount();
    void updateThumbnailWork();
    void countThumbnailWorkDone();

    PhotoCatalog* _catalog = nullptr;
    PhotoCatalogSubscription _subscription;
    std::uint64_t _generation = 0;
    PhotoCatalog::QueryScope _scope;
    PhotoFilter _filter;
    QStringList _unknownKeywords;
    QSet<std::int64_t> _scopeCollections;
    QTimer _loadRetryTimer;
    std::uint64_t _loadGeneration = 0;
    QFutureWatcher<LoadResultPtr>* _loadWatcher = nullptr;
    std::shared_ptr<std::atomic<bool>> _loadCancel;
    bool _loadQueued = false;
    bool _loading = false;
    bool _thumbnailReadsHeld = false;
    bool _backgroundWanted = true;
    bool _exportRunning = false;
    std::vector<PhotoCatalog::Change> _changesDuringLoad;
    QString _lastError;

    std::vector<Row> _rows;
    QStringList _folders;
    QHash<QString, int> _folderIndexByPath;
    QHash<std::int64_t, int> _imageRows;
    QHash<std::int64_t, int> _takeRows;
    QSet<std::int64_t> _expanded;

    QPixmap _placeholder;
    mutable QHash<std::int64_t, QPixmap> _thumbnails;
    std::deque<std::int64_t> _thumbnailOrder;
    mutable std::deque<std::int64_t> _queue;
    mutable QSet<std::int64_t> _requested;
    QSet<std::int64_t> _inFlight;
    QSet<std::int64_t> _failed;
    QSet<std::int64_t> _cacheUnusable;
    mutable bool _queueScheduled = false;
    mutable int _requestedCount = 0;
    int _loadedCount = 0;
    int _decodeCount = 0;
    std::unique_ptr<QThreadPool> _pool;
    std::unique_ptr<QThreadPool> _loadPool; ///< one thread, so a load never queues behind decodes
    PhotoThumbnailRenderer _renderer;
    QHash<std::int64_t, QPixmap> _rendered;
    std::deque<std::int64_t> _renderedOrder;
    QHash<std::int64_t, QString> _renderErrors;
    QHash<std::int64_t, std::int64_t> _retryableRenderErrors;
    QTimer _renderRetryTimer;
    QTimer _scanTimer;
    bool _scanActive = false;
    std::int64_t _scanCursor = 0;
    std::int64_t _scanUnread = 0; ///< counted takes past _scanCursor still to queue
    std::int64_t _scanCountCursor = 0;
    bool _scanCounted = true;
    bool _regenerationDropped = false;
    bool _thumbnailWorkSuppressed = false;
    struct Regeneration {
        std::int64_t imageId = 0;
        std::int64_t takeId = -1; ///< -1 for every take of the image
        bool shown = false;
    };
    std::deque<Regeneration> _regenerations;
    std::set<std::int64_t> _takesChangedImages;
    int _backgroundReported = 0;
    bool _thumbnailWorkActive = false;
    int _thumbnailWorkDone = 0;
    int _thumbnailWorkTotalReported = 0;
    int _thumbnailWorkDoneReported = 0;
    QString _thumbnailWorkMessageReported;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoLibraryModel_h
