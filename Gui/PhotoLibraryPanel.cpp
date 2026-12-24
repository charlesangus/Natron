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

#include "PhotoLibraryPanel.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QDebug>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QFutureWatcher>
#include <QtCore/QItemSelectionModel>
#include <QtCore/QMetaObject>
#include <QtCore/QMimeData>
#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtCore/QSignalBlocker>
#include <QtCore/QStringList>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtCore/QVariant>
#include <QtGui/QAction>
#include <QtGui/QDropEvent>
#include <QtGui/QFont>
#include <QtGui/QKeyEvent>
#include <QtGui/QKeySequence>
#include <QtGui/QMouseEvent>
#include <QtGui/QStandardItemModel>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QInputDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListView>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QProgressBar>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QSlider>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QStyle>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QTreeView>
#include <QtWidgets/QVBoxLayout>

#include "Engine/AppManager.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoExport.h"
#include "Engine/Photo/PhotoImport.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/PhotoTemplates.h"
#include "Engine/Settings.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/PhotoCatalogSubscription.h"
#include "Gui/PhotoExportDialog.h"
#include "Gui/PhotoFilterBar.h"
#include "Gui/PhotoLibraryModel.h"
#include "Gui/PhotoLibraryTileDelegate.h"
#include "Gui/PhotoLoupe.h"
#include "Gui/PhotoMetadataPane.h"
#include "Gui/PhotoMetadataSyncDialog.h"
#include "Gui/ProgressPanel.h"
#include "Gui/ProgressTaskInfo.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kMaxRecentCatalogs = 10;
constexpr int kFolderIdRole = Qt::UserRole + 1;
constexpr int kCollectionIdRole = Qt::UserRole + 2;
constexpr int kCollectionKindRole = Qt::UserRole + 3;
constexpr int kSidebarRetryMs = 250;
// Coalesces the sidebar and picker refresh over a burst of edits, such as tagging many images.
constexpr int kSidebarDebounceMs = 100;
constexpr const char* kRecentKey = "photoRecentCatalogs";
constexpr const char* kLastKey = "photoLastCatalog";
constexpr const char* kTileSizeKey = "photoLibraryTileSize";
constexpr const char* kPasteFieldsKey = "photoLibraryPasteMetadataFields";
constexpr const char* kSyncFieldsKey = "photoLibrarySyncMetadataFields";
constexpr QKeyCombination kCopyDevelopKey(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_C);
constexpr QKeyCombination kPasteDevelopKey(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_V);

/// What a worker thread tells the GUI thread while it holds the catalog.
struct JobShared {
    std::mutex mutex;
    std::size_t done = 0;
    std::size_t total = 0;
    QString text;
    std::atomic<bool> cancel { false };
};

struct JobResult {
    QString error;
    QString summary;
    bool errorOnStatusLine = false;
};

/// The sidebar's collections and the filter pickers' lists, read together on a worker.
struct SidebarLists {
    bool interrupted = false;
    std::string collectionsError;
    std::vector<PhotoCatalog::CollectionRow> collections;
    std::string choicesError;
    std::vector<std::string> cameras;
    std::vector<std::string> lenses;
    std::vector<PhotoCatalog::KeywordRow> keywords;
};
using SidebarListsPtr = std::shared_ptr<SidebarLists>;

SidebarListsPtr
readSidebarLists(PhotoCatalog* catalog, const std::shared_ptr<std::atomic<bool>>& cancel)
{
    SidebarListsPtr lists = std::make_shared<SidebarLists>();
    PhotoCatalog::PreemptibleReads reads(*catalog, cancel.get());
    lists->collectionsError = catalog->listCollections(&lists->collections);
    std::string error = lists->collectionsError.empty() ? catalog->listCameras(&lists->cameras) : lists->collectionsError;
    if (error.empty()) {
        error = catalog->listLenses(&lists->lenses);
    }
    if (error.empty()) {
        error = catalog->listKeywords(&lists->keywords);
    }
    lists->choicesError = error;
    lists->interrupted = reads.interrupted() || cancel->load();
    return lists;
}

QString
fromStd(const std::string& s)
{
    return QString::fromStdString(s);
}

// The tile view handles these keys itself, so the actions carry them as text only: a real
// shortcut on a menu action would fire wherever the focus is in the window.
QString
withShortcut(const QString& text, QKeyCombination key)
{
    return text + QLatin1Char('\t') + QKeySequence(key).toString(QKeySequence::NativeText);
}

QString
scopeText(const PhotoCatalog::QueryScope& scope)
{
    switch (scope.kind) {
    case PhotoCatalog::QueryScope::Kind::eFolder:
        return QStringLiteral("folder:%1").arg(scope.id);
    case PhotoCatalog::QueryScope::Kind::eCollection:
        return QStringLiteral("collection:%1").arg(scope.id);
    case PhotoCatalog::QueryScope::Kind::eCatalog:
        break;
    }

    return QStringLiteral("catalog");
}

QString
collectionKindText(PhotoCatalog::CollectionKind kind)
{
    switch (kind) {
    case PhotoCatalog::CollectionKind::eSet:
        return QStringLiteral("set");
    case PhotoCatalog::CollectionKind::eSmart:
        return QStringLiteral("smart");
    case PhotoCatalog::CollectionKind::eManual:
        break;
    }

    return QStringLiteral("manual");
}

QString
catalogFilter()
{
    return QObject::tr("Photo catalogs (*%1)").arg(fromStd(PhotoCatalog::extension()));
}

class PhotoImportDialog : public QDialog {
public:
    explicit PhotoImportDialog(QWidget* parent)
        : QDialog(parent)
    {
        setObjectName(QStringLiteral("PhotoImportDialog"));
        setWindowTitle(tr("Import Photos"));
        QVBoxLayout* layout = new QVBoxLayout(this);

        layout->addWidget(new QLabel(tr("Source folders:"), this));
        sources = new QListWidget(this);
        sources->setObjectName(QStringLiteral("photoImportSources"));
        sources->setSelectionMode(QAbstractItemView::ExtendedSelection);
        layout->addWidget(sources);
        QHBoxLayout* sourceButtons = new QHBoxLayout();
        QPushButton* add = new QPushButton(tr("Add Folder..."), this);
        QPushButton* remove = new QPushButton(tr("Remove"), this);
        sourceButtons->addWidget(add);
        sourceButtons->addWidget(remove);
        sourceButtons->addStretch();
        layout->addLayout(sourceButtons);

        recursive = new QCheckBox(tr("Include subfolders"), this);
        recursive->setObjectName(QStringLiteral("photoImportRecursive"));
        recursive->setChecked(true);
        layout->addWidget(recursive);

        QFormLayout* form = new QFormLayout();
        mode = new QComboBox(this);
        mode->setObjectName(QStringLiteral("photoImportMode"));
        mode->addItem(tr("In place"));
        mode->addItem(tr("Copy"));
        mode->setToolTip(tr("In place leaves each image where it is. Copy first copies each image and its sidecar under the destination, skipping images already in the catalog."));
        form->addRow(tr("Mode:"), mode);

        destination = new QLineEdit(this);
        destination->setObjectName(QStringLiteral("photoImportDestination"));
        QPushButton* browse = new QPushButton(tr("Browse..."), this);
        QHBoxLayout* destinationRow = new QHBoxLayout();
        destinationRow->addWidget(destination);
        destinationRow->addWidget(browse);
        form->addRow(tr("Destination:"), destinationRow);

        dateTemplate = new QLineEdit(fromStd(PhotoImportOptions().dateTemplate), this);
        dateTemplate->setObjectName(QStringLiteral("photoImportTemplate"));
        dateTemplate->setToolTip(tr("The folder under the destination each image is copied to. {YYYY}, {YY}, {MM} and {DD} take the capture date."));
        form->addRow(tr("Date Template:"), dateTemplate);
        layout->addLayout(form);

        problem = new QLabel(this);
        problem->setObjectName(QStringLiteral("photoImportProblem"));
        problem->setWordWrap(true);
        problem->setStyleSheet(QStringLiteral("color: #e05050;"));
        problem->hide();
        layout->addWidget(problem);

        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Import"));
        layout->addWidget(buttons);

        auto syncMode = [this]() {
            const bool copy = mode->currentIndex() == 1;
            destination->setEnabled(copy);
            dateTemplate->setEnabled(copy);
        };
        syncMode();
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncMode);
        connect(add, &QPushButton::clicked, this, [this]() {
            const QString dir = QFileDialog::getExistingDirectory(this, tr("Add Source Folder"));
            if (!dir.isEmpty()) {
                sources->addItem(dir);
            }
        });
        connect(remove, &QPushButton::clicked, this, [this]() {
            qDeleteAll(sources->selectedItems());
        });
        connect(browse, &QPushButton::clicked, this, [this]() {
            const QString dir = QFileDialog::getExistingDirectory(this, tr("Destination Folder"), destination->text());
            if (!dir.isEmpty()) {
                destination->setText(dir);
            }
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
            if (sources->count() == 0) {
                showProblem(tr("Add at least one source folder."));

                return;
            }
            if (mode->currentIndex() == 1) {
                if (destination->text().trimmed().isEmpty()) {
                    showProblem(tr("Choose a destination folder for the copies."));

                    return;
                }
                const std::string templateProblem = PhotoImport::checkDateTemplate(dateTemplate->text().toStdString());
                if (!templateProblem.empty()) {
                    showProblem(fromStd(templateProblem));

                    return;
                }
            }
            accept();
        });
    }

    PhotoImportOptions options() const
    {
        PhotoImportOptions result;
        for (int i = 0; i < sources->count(); ++i) {
            result.sources.push_back(sources->item(i)->text().toStdString());
        }
        result.recursive = recursive->isChecked();
        if (mode->currentIndex() == 1) {
            result.mode = PhotoImportOptions::Mode::eCopy;
            result.destination = destination->text().trimmed().toStdString();
            result.dateTemplate = dateTemplate->text().toStdString();
        }

        return result;
    }

    QListWidget* sources;
    QCheckBox* recursive;
    QComboBox* mode;
    QLineEdit* destination;
    QLineEdit* dateTemplate;

private:
    void showProblem(const QString& text)
    {
        problem->setText(text);
        problem->show();
    }

    QLabel* problem;
};

QString
importSummary(const PhotoImportResult& r)
{
    QString text = QObject::tr("Imported %1 of %2 images").arg(r.added).arg(r.found);
    if (r.alreadyInCatalog) {
        text += QObject::tr(", %1 already in the catalog").arg(r.alreadyInCatalog);
    }
    if (r.skippedDuplicates) {
        text += QObject::tr(", %1 duplicates skipped").arg(r.skippedDuplicates);
    }
    if (!r.problems.empty()) {
        text += QObject::tr(", %1 problems").arg(r.problems.size());
    }
    if (r.cancelled) {
        text += QObject::tr(" (cancelled)");
    }

    return text;
}

// Scrolling moves the grid by whole tile rows and stops with a row on the top edge, so the eye can
// follow how far the grid moved; only a slider drag passes through unaligned positions.
class RowSnappedGridView : public QListView {
public:
    explicit RowSnappedGridView(QWidget* parent)
        : QListView(parent)
    {
        QScrollBar* bar = verticalScrollBar();
        bar->installEventFilter(this);
        QObject::connect(bar, &QAbstractSlider::actionTriggered, this, [this, bar](int action) {
            if (rowPitch() <= 0) {
                return;
            }
            switch (action) {
            case QAbstractSlider::SliderSingleStepAdd:
                bar->setSliderPosition(rowTarget(bar->value(), 1));
                break;
            case QAbstractSlider::SliderSingleStepSub:
                bar->setSliderPosition(rowTarget(bar->value(), -1));
                break;
            case QAbstractSlider::SliderPageStepAdd:
                bar->setSliderPosition(rowTarget(bar->value(), visibleRows()));
                break;
            case QAbstractSlider::SliderPageStepSub:
                bar->setSliderPosition(rowTarget(bar->value(), -visibleRows()));
                break;
            default:
                break;
            }
        });
        QObject::connect(bar, &QAbstractSlider::sliderReleased, this, [this, bar]() {
            const int pitch = rowPitch();
            if (pitch > 0 && bar->value() < bar->maximum()) {
                bar->setValue(std::clamp((bar->value() + pitch / 2) / pitch * pitch, bar->minimum(), bar->maximum()));
            }
        });
    }

    int rowPitch() const
    {
        const QAbstractItemModel* m = model();
        if (!m || m->rowCount() == 0) {
            return 0;
        }
        const QSize grid = gridSize();
        const int height = grid.isValid() ? grid.height() : sizeHintForIndex(m->index(0, 0)).height() + spacing();

        return std::max(1, height);
    }

    void scrollTo(const QModelIndex& index, ScrollHint hint = EnsureVisible) override
    {
        QListView::scrollTo(index, hint);
        const int pitch = rowPitch();
        QScrollBar* bar = verticalScrollBar();
        const int value = bar->value();
        if (pitch <= 0 || !index.isValid() || value % pitch == 0 || value == bar->maximum()) {
            return;
        }
        // Rounding down keeps the tile's top in view and rounding up keeps its bottom; up is taken
        // only when the top stays in view as well, which is the case after scrolling down to it.
        const int above = value / pitch * pitch;
        const int below = std::min(above + pitch, bar->maximum());
        const int tileTop = visualRect(index).top() + value;
        bar->setValue(tileTop >= below ? below : above);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* e) override
    {
        if (watched == verticalScrollBar() && e->type() == QEvent::Wheel && scrollRows(static_cast<QWheelEvent*>(e))) {
            return true;
        }

        return QListView::eventFilter(watched, e);
    }

    void updateGeometries() override
    {
        QListView::updateGeometries();
        const int pitch = rowPitch();
        if (pitch > 0) {
            verticalScrollBar()->setSingleStep(pitch);
            verticalScrollBar()->setPageStep(visibleRows() * pitch);
        }
    }

    void wheelEvent(QWheelEvent* e) override
    {
        if (!scrollRows(e)) {
            QListView::wheelEvent(e);
        }
    }

private:
    bool scrollRows(QWheelEvent* e)
    {
        const int pitch = rowPitch();
        if (pitch <= 0 || (e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier)) || e->angleDelta().y() == 0) {
            return false;
        }
        if (e->phase() == Qt::ScrollBegin) {
            _pixels = 0;
        }
        // Trackpads report pixels and fine-resolution wheels report fractions of a notch; both are
        // summed until they make up a whole row, and a change of direction drops the remainder.
        int rows = 0;
        if (!e->pixelDelta().isNull()) {
            const int delta = e->pixelDelta().y();
            if (_pixels != 0 && (delta > 0) != (_pixels > 0)) {
                _pixels = 0;
            }
            _pixels += delta;
            rows = _pixels / pitch;
            _pixels -= rows * pitch;
        } else {
            const int delta = e->angleDelta().y();
            if (_eighths != 0 && (delta > 0) != (_eighths > 0)) {
                _eighths = 0;
            }
            _eighths += delta;
            rows = _eighths / QWheelEvent::DefaultDeltasPerStep;
            _eighths -= rows * QWheelEvent::DefaultDeltasPerStep;
        }
        e->accept();
        if (rows != 0) {
            QScrollBar* bar = verticalScrollBar();
            bar->setValue(rowTarget(bar->value(), -rows));
        }

        return true;
    }

    int visibleRows() const
    {
        const int pitch = rowPitch();

        return pitch > 0 ? std::max(1, viewport()->height() / pitch) : 1;
    }

    // From a position between two rows the first step down lands on the lower row and the first
    // step up on the upper one, so a scroll never skips a row it only partly showed.
    int rowTarget(int value, int rows) const
    {
        const int pitch = rowPitch();
        const QScrollBar* bar = verticalScrollBar();
        const int base = rows > 0 ? value / pitch : (value + pitch - 1) / pitch;

        return std::clamp((base + rows) * pitch, bar->minimum(), bar->maximum());
    }

    int _pixels = 0;
    int _eighths = 0;
};
} // namespace

struct PhotoLibraryPanel::Implementation {
    PhotoLibraryPanel* panel;
    Gui* gui;
    std::shared_ptr<PhotoCatalog> catalog;
    PhotoLibraryModel* model;
    PhotoLibraryTileDelegate* delegate;

    QStackedWidget* stack;
    QListView* view;
    QTreeView* folders;
    QStandardItemModel* folderModel;
    PhotoFilterBar* filterBar = nullptr;
    PhotoMetadataPane* metadata = nullptr;
    QTreeView* collections = nullptr;
    QStandardItemModel* collectionModel = nullptr;
    QTreeView* smartCollections = nullptr;
    QStandardItemModel* smartModel = nullptr;
    QToolButton* newCollection = nullptr;
    QToolButton* newSmartCollection = nullptr;
    QTimer* sidebarTimer = nullptr;
    QFutureWatcher<SidebarListsPtr>* sidebarWatcher = nullptr;
    std::shared_ptr<std::atomic<bool>> sidebarCancel;
    bool sidebarQueued = false;
    std::unique_ptr<QThreadPool> sidebarPool;
    PhotoCatalogSubscription subscription;
    std::vector<PhotoCatalog::CollectionRow> collectionRows;
    QSlider* tileSize;
    QCheckBox* autoAdvance;
    QProgressBar* progress;
    QPushButton* cancel;
    QLabel* status;

    QAction* actionNew;
    QAction* actionOpen;
    QMenu* menuRecent;
    QAction* actionImport;
    QAction* actionRescan;
    QAction* actionRelocate;
    QAction* actionSave;
    QAction* actionRead;
    QAction* actionCopyMetadata = nullptr;
    QAction* actionPasteMetadata = nullptr;
    QAction* actionSyncMetadata = nullptr;
    QAction* actionExport = nullptr;
    QAction* actionOpenTake = nullptr;
    QAction* actionNewTake = nullptr;
    QAction* actionCopyDevelop = nullptr;
    QAction* actionPasteDevelop = nullptr;
    QAction* actionUndoPasteDevelop = nullptr;
    QAction* actionBackgroundThumbnails = nullptr;
    QAction* actionRegenerateThumbnails = nullptr;
    ProgressTaskInfoPtr thumbnailTask;
    QPointer<ProgressPanel> thumbnailProgress;
    QPushButton* exportButton = nullptr;
    PhotoExportQueue* exportQueue = nullptr;
    bool metadataCopied = false;
    PhotoCatalog::MetadataFields copiedMetadata;
    QString copiedFrom;
    std::string copiedDevelop;
    QString copiedDevelopFrom;
    // Set when copiedDevelop is a temporary file of the default develop of an image with no take:
    // the image it reads, which the paste is given as it cannot find it from the file's name.
    std::string copiedDevelopImage;
    // Project loads and saves need the main thread, so the files are written here one target per
    // event-loop turn; only the catalog writes go to the job worker.
    std::unique_ptr<PhotoDevelopPaste> paste;
    bool pasteStopped = false;
    std::shared_ptr<PasteDevelopBatch> lastPaste;

    std::shared_ptr<JobShared> shared;
    QFutureWatcher<JobResult>* watcher;
    QTimer* pollTimer;
    QString message;
    std::int64_t selectedFolder = 0;
    std::unique_ptr<PhotoLoupe> loupe;
    QTimer* loupeTimer = nullptr;
    // A model reset drops the view's selection, so a reload after a job or a relocation would
    // leave the pane and keyword tree showing nothing; these carry the tiles across the reset.
    std::vector<std::int64_t> heldImages;
    std::vector<std::int64_t> heldTakes;
    std::int64_t heldCurrentImage = -1;
    std::int64_t heldCurrentTake = -1;

    Implementation(PhotoLibraryPanel* p, Gui* g)
        : panel(p)
        , gui(g)
        , model(nullptr)
        , delegate(nullptr)
        , stack(nullptr)
        , view(nullptr)
        , folders(nullptr)
        , folderModel(nullptr)
        , tileSize(nullptr)
        , autoAdvance(nullptr)
        , progress(nullptr)
        , cancel(nullptr)
        , status(nullptr)
        , actionNew(nullptr)
        , actionOpen(nullptr)
        , menuRecent(nullptr)
        , actionImport(nullptr)
        , actionRescan(nullptr)
        , actionRelocate(nullptr)
        , actionSave(nullptr)
        , actionRead(nullptr)
        , watcher(nullptr)
        , pollTimer(nullptr)
    {
    }

    /// Jobs waiting for the metadata pane's queued edits count too.
    int waitingJobs = 0;

    bool busy() const { return waitingJobs > 0 || (watcher && watcher->isRunning()); }

    void buildUi();
    QTreeView* addSidebarSection(QSplitter* sidebar, const QString& title, const QString& objectName, QStandardItemModel* items, QToolButton* button);
    void buildActions(QMenu* menu);
    void regenerateThumbnails();
    void updateStatusText();
    void updateThumbnailTask();
    void endThumbnailTask();
    void onThumbnailTaskCanceled();
    void rebuildFolders();
    void refreshSidebar();
    void finishSidebar(QFutureWatcher<SidebarListsPtr>* finished);
    void stopSidebar();
    void rebuildCollections(std::vector<PhotoCatalog::CollectionRow> rows);
    void subscribeTo(PhotoCatalog* next);
    /// Stops the window's saves recording takes into the catalog this panel is letting go of.
    void releaseAppCatalog();
    // Kept apart from gui, which the window tears down before it destroys this panel.
    AppInstanceWPtr catalogApp;
    void showScope(const PhotoCatalog::QueryScope& scope, QTreeView* from);
    const PhotoCatalog::CollectionRow* collectionRow(std::int64_t id) const;
    QString collectionPath(std::int64_t id) const;
    bool isNestedIn(std::int64_t id, std::int64_t ancestor) const;
    std::vector<std::pair<QString, std::int64_t>> collectionsOfKind(PhotoCatalog::CollectionKind kind) const;
    std::int64_t manualCollectionAt(const QPoint& pos) const;
    bool askName(const QString& title, const QString& label, const QString& initial, QString* name);
    bool succeeded(const std::string& error);
    void createCollection(std::int64_t parentId, PhotoCatalog::CollectionKind kind);
    void saveSmartCollection(std::int64_t parentId);
    void renameCollection(std::int64_t id);
    void deleteCollection(std::int64_t id);
    void moveCollection(std::int64_t id, std::int64_t parentId);
    void changeMembers(std::int64_t id, bool add, const std::vector<std::int64_t>& imageIds);
    void showCollectionMenu(QTreeView* tree, const QPoint& pos);
    std::vector<std::int64_t> selectedImageIds() const;
    void rebuildRecentMenu();
    void updateState();
    void showMessage(const QString& text);
    void showError(const QString& text);
    bool askCatalogPath(bool create, QString* path);
    void rememberCatalog(const QString& path);
    using JobWork = std::function<JobResult(const std::shared_ptr<JobShared>&, PhotoCatalog::ImportLease&)>;
    // stopsBackground: the job rewrites what the background scan reads, so the scan stops once the
    // job holds the catalog; the refresh that follows the job starts it again.
    void startJob(const QString& label, bool cancellable, const JobWork& work, bool stopsBackground = false);
    void runJob(const QString& label, bool cancellable, const JobWork& work, bool stopsBackground);
    // For work whose catalog calls all go through runQueuedWrite: it needs no lease, so it is
    // never refused by another holder.
    using QueuedWork = std::function<JobResult()>;
    void startQueuedJob(const QString& label, const QueuedWork& work);
    void runQueuedJob(const QString& label, const QueuedWork& work);
    void launchJob(const QString& label, bool cancellable, const std::function<JobResult(const std::shared_ptr<JobShared>&)>& work);
    void finishJob();
    void pollJob();
    void selection(std::vector<std::int64_t>* imageIds, std::vector<std::int64_t>* takeIds) const;
    void exportSelection();
    void showSelectionMetadata();
    void holdSelection();
    void restoreSelection();
    /// The current tile when it is selected, else the first selected one; invalid when nothing is.
    QModelIndex currentTile() const;
    /// The tile metadata is copied from and takes open from: currentTile(). False when nothing is
    /// selected.
    bool sourceTile(PhotoCatalog::ItemKind* kind, std::int64_t* id, QString* name) const;
    /// The catalog item an index shows and its display name. False for an invalid index.
    static bool tileAt(const QModelIndex& index, PhotoCatalog::ItemKind* kind, std::int64_t* id, QString* name);
    bool pickFields(const QString& title, const QString& intro, const QString& applyText, const PhotoCatalog::MetadataFields& fields,
                    const char* settingsKey, unsigned* mask);
    void copyMetadata();
    void copyWrittenMetadata();
    void pasteMetadata();
    void syncMetadata();
    void syncWrittenMetadata();
    void copyDevelop();
    void copyWrittenDevelop();
    /// Forgets the copied develop, removing its file when it is a temporary one.
    void dropCopiedDevelop();
    /// The latest version of the tile's take, or of an image tile's default take, as the catalog
    /// records it. False after reporting a catalog error; *found tells whether there is a take.
    bool takeOfTile(PhotoCatalog::ItemKind kind, std::int64_t id, TakeName* take, bool* found);
    void openTileTake();
    /// Opens the take of the given tile, so a double-click acts on the tile clicked whatever the selection is.
    void openTakeOfTile(const QModelIndex& index);
    void openWrittenTileTake(PhotoCatalog::ItemKind kind, std::int64_t id, const QString& name);
    void newTileTake();
    void createWrittenTake(std::int64_t imageId, const std::string& takeName, const std::string& templatePath);
    void openTakeFile(const TakeName& take);
    void pasteDevelop();
    void startPaste(const std::vector<PasteDevelopTarget>& targets);
    void stepPaste();
    void finishPaste();
    void undoPasteDevelop();
    /// True for the keys of the develop actions, which the tile view takes before any shortcut.
    static bool isDevelopKey(const QKeyEvent* e);
    /// Writes on the job worker: keywords for thousands of tiles take long enough to stall the GUI.
    void applyMetadataJob(const QString& label, const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds,
                          const PhotoCatalog::MetadataFields& fields, unsigned mask, const QString& summary);
    void runSidecar(bool write);
    enum CullField {
        eCullRating,
        eCullPick,
        eCullLabel,
    };

    bool handleKey(const QKeyEvent* e);
    void cull(CullField field, int value);
    void toggleStack(const QModelIndex& index);
    void showContextMenu(const QPoint& pos);
    void refreshLoupe();
    void closeLoupe(bool rerender = true);
    void publishLoupe(const QString& error);
};

void
PhotoLibraryPanel::Implementation::buildUi()
{
    QVBoxLayout* outer = new QVBoxLayout(panel);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(2);
    stack = new QStackedWidget(panel);
    outer->addWidget(stack, 1);

    QWidget* empty = new QWidget(stack);
    QVBoxLayout* emptyLayout = new QVBoxLayout(empty);
    emptyLayout->addStretch();
    QLabel* hint = new QLabel(tr("No catalog is open."), empty);
    hint->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(hint);
    QHBoxLayout* emptyButtons = new QHBoxLayout();
    emptyButtons->addStretch();
    QPushButton* newButton = new QPushButton(tr("New Catalog..."), empty);
    newButton->setObjectName(QStringLiteral("photoLibraryNewButton"));
    QPushButton* openButton = new QPushButton(tr("Open Catalog..."), empty);
    openButton->setObjectName(QStringLiteral("photoLibraryOpenButton"));
    emptyButtons->addWidget(newButton);
    emptyButtons->addWidget(openButton);
    emptyButtons->addStretch();
    emptyLayout->addLayout(emptyButtons);
    emptyLayout->addStretch();
    stack->addWidget(empty);
    QObject::connect(newButton, &QPushButton::clicked, panel, &PhotoLibraryPanel::newCatalog);
    QObject::connect(openButton, &QPushButton::clicked, panel, &PhotoLibraryPanel::openCatalog);

    QSplitter* splitter = new QSplitter(Qt::Horizontal, stack);
    QSplitter* sidebar = new QSplitter(Qt::Vertical, splitter);
    sidebar->setObjectName(QStringLiteral("photoLibrarySidebar"));
    sidebar->setChildrenCollapsible(false);
    folderModel = new QStandardItemModel(panel);
    folders = addSidebarSection(sidebar, tr("Folders"), QStringLiteral("photoLibraryFolders"), folderModel, nullptr);
    folders->setMinimumWidth(120);

    newCollection = new QToolButton(panel);
    newCollection->setObjectName(QStringLiteral("photoLibraryNewCollection"));
    newCollection->setText(tr("New..."));
    newCollection->setToolTip(tr("Create a collection; the arrow also offers a collection set, which groups collections"));
    newCollection->setAutoRaise(true);
    newCollection->setPopupMode(QToolButton::MenuButtonPopup);
    QMenu* newMenu = new QMenu(newCollection);
    newMenu->setObjectName(QStringLiteral("photoLibraryNewCollectionMenu"));
    newMenu->addAction(tr("New Collection..."), panel, [this]() { createCollection(0, PhotoCatalog::CollectionKind::eManual); });
    newMenu->addAction(tr("New Collection Set..."), panel, [this]() { createCollection(0, PhotoCatalog::CollectionKind::eSet); });
    newCollection->setMenu(newMenu);
    QObject::connect(newCollection, &QToolButton::clicked, panel, [this]() { createCollection(0, PhotoCatalog::CollectionKind::eManual); });
    collectionModel = new QStandardItemModel(panel);
    collections = addSidebarSection(sidebar, tr("Collections"), QStringLiteral("photoLibraryCollections"), collectionModel, newCollection);
    collections->viewport()->setAcceptDrops(true);
    collections->viewport()->installEventFilter(panel);

    newSmartCollection = new QToolButton(panel);
    newSmartCollection->setObjectName(QStringLiteral("photoLibraryNewSmartCollection"));
    newSmartCollection->setText(tr("New..."));
    newSmartCollection->setToolTip(tr("Save the current filter as a smart collection"));
    newSmartCollection->setAutoRaise(true);
    QObject::connect(newSmartCollection, &QToolButton::clicked, panel, [this]() { saveSmartCollection(0); });
    smartModel = new QStandardItemModel(panel);
    smartCollections = addSidebarSection(sidebar, tr("Smart Collections"), QStringLiteral("photoLibrarySmartCollections"), smartModel, newSmartCollection);
    sidebar->setSizes({ 260, 160, 120 });

    for (QTreeView* tree : { collections, smartCollections }) {
        tree->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(tree, &QWidget::customContextMenuRequested, panel, [this, tree](const QPoint& pos) { showCollectionMenu(tree, pos); });
        QObject::connect(tree->selectionModel(), &QItemSelectionModel::currentChanged, panel, [this, tree](const QModelIndex& current) {
            if (!current.isValid() || !catalog) {
                return;
            }
            const auto kind = static_cast<PhotoCatalog::CollectionKind>(current.data(kCollectionKindRole).toInt());
            if (kind == PhotoCatalog::CollectionKind::eSet) {
                return;
            }
            PhotoCatalog::QueryScope scope;
            scope.kind = PhotoCatalog::QueryScope::Kind::eCollection;
            scope.id = current.data(kCollectionIdRole).toLongLong();
            showScope(scope, tree);
        });
    }

    QWidget* grid = new QWidget(splitter);
    QVBoxLayout* gridLayout = new QVBoxLayout(grid);
    gridLayout->setContentsMargins(0, 0, 0, 0);
    gridLayout->setSpacing(0);
    filterBar = new PhotoFilterBar(grid);
    gridLayout->addWidget(filterBar);

    model = new PhotoLibraryModel(panel);
    delegate = new PhotoLibraryTileDelegate(panel);
    view = new RowSnappedGridView(grid);
    gridLayout->addWidget(view, 1);
    view->setObjectName(QStringLiteral("photoLibraryView"));
    view->setModel(model);
    view->setItemDelegate(delegate);
    view->setViewMode(QListView::IconMode);
    view->setResizeMode(QListView::Adjust);
    view->setMovement(QListView::Static);
    view->setDragEnabled(true);
    view->setDragDropMode(QAbstractItemView::DragOnly);
    view->setDefaultDropAction(Qt::CopyAction);
    view->setUniformItemSizes(true);
    view->setLayoutMode(QListView::Batched);
    view->setBatchSize(256);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    view->setSpacing(0);
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    view->installEventFilter(panel);
    view->viewport()->installEventFilter(panel);
    QObject::connect(view, &QWidget::customContextMenuRequested, panel, [this](const QPoint& pos) { showContextMenu(pos); });
    QObject::connect(view, &QAbstractItemView::doubleClicked, panel, [this](const QModelIndex& index) {
        if (index.isValid() && !index.data(PhotoLibraryModel::MissingRole).toBool()) {
            openTakeOfTile(index);
        }
    });

    metadata = new PhotoMetadataPane(splitter);
    QObject::connect(metadata, &PhotoMetadataPane::editFailed, panel, [this](const QString& error) { succeeded(error.toStdString()); });

    splitter->addWidget(sidebar);
    splitter->addWidget(grid);
    splitter->addWidget(metadata);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);
    splitter->setSizes({ 200, 600, 280 });
    stack->addWidget(splitter);

    QHBoxLayout* bar = new QHBoxLayout();
    bar->setContentsMargins(4, 0, 4, 2);
    QToolButton* menuButton = new QToolButton(panel);
    menuButton->setObjectName(QStringLiteral("photoLibraryMenuButton"));
    menuButton->setText(tr("Stills Library"));
    menuButton->setToolTip(tr("Catalog, import, metadata, export, take and develop actions"));
    menuButton->setPopupMode(QToolButton::InstantPopup);
    menuButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    QMenu* libraryMenu = new QMenu(menuButton);
    libraryMenu->setObjectName(QStringLiteral("photoLibraryMenu"));
    libraryMenu->setToolTipsVisible(true);
    menuButton->setMenu(libraryMenu);
    bar->addWidget(menuButton);
    status = new QLabel(panel);
    status->setObjectName(QStringLiteral("photoLibraryStatus"));
    progress = new QProgressBar(panel);
    progress->setObjectName(QStringLiteral("photoLibraryProgress"));
    progress->setMaximumWidth(260);
    progress->setVisible(false);
    cancel = new QPushButton(tr("Cancel"), panel);
    cancel->setObjectName(QStringLiteral("photoLibraryCancel"));
    cancel->setVisible(false);
    QLabel* sizeLabel = new QLabel(tr("Size"), panel);
    tileSize = new QSlider(Qt::Horizontal, panel);
    tileSize->setObjectName(QStringLiteral("photoLibraryTileSize"));
    tileSize->setRange(96, 320);
    tileSize->setMaximumWidth(140);
    tileSize->setToolTip(tr("Thumbnail size"));
    exportButton = new QPushButton(tr("Export..."), panel);
    exportButton->setObjectName(QStringLiteral("photoLibraryExportButton"));
    exportButton->setToolTip(tr("Renders the selected tiles' takes to files through an export preset."));
    bar->addWidget(status, 1);
    bar->addWidget(progress);
    bar->addWidget(cancel);
    bar->addWidget(exportButton);
    autoAdvance = new QCheckBox(tr("Auto-advance"), panel);
    autoAdvance->setObjectName(QStringLiteral("photoLibraryAutoAdvance"));
    autoAdvance->setToolTip(tr("After a rating, pick or label, move to the next tile."));
    bar->addWidget(autoAdvance);
    bar->addWidget(sizeLabel);
    bar->addWidget(tileSize);
    exportQueue = new PhotoExportQueue(gui, panel);
    QObject::connect(exportQueue, &PhotoExportQueue::runningChanged, model, &PhotoLibraryModel::setExportRunning);
    outer->addWidget(exportQueue);
    outer->addLayout(bar);
    QObject::connect(exportButton, &QPushButton::clicked, panel, [this]() { exportSelection(); });
    buildActions(libraryMenu);

    QSettings settings;
    const int size = std::clamp(settings.value(QString::fromUtf8(kTileSizeKey), 160).toInt(), tileSize->minimum(), tileSize->maximum());
    tileSize->setValue(size);
    delegate->setTileSize(size);
    QObject::connect(tileSize, &QSlider::valueChanged, panel, [this](int value) {
        delegate->setTileSize(value);
        view->doItemsLayout();
        view->viewport()->update();
        QSettings().setValue(QString::fromUtf8(kTileSizeKey), value);
    });

    QObject::connect(folders->selectionModel(), &QItemSelectionModel::currentChanged, panel, [this](const QModelIndex& current) {
        if (!current.isValid() || !catalog) {
            return;
        }
        PhotoCatalog::QueryScope scope;
        const std::int64_t id = current.data(kFolderIdRole).toLongLong();
        if (id != 0) {
            scope.kind = PhotoCatalog::QueryScope::Kind::eFolder;
            scope.id = id;
        }
        showScope(scope, folders);
    });
    QObject::connect(filterBar, &PhotoFilterBar::filterChanged, panel, [this]() {
        message.clear();
        model->setFilter(filterBar->filter());
        updateState();
    });
    QObject::connect(filterBar, &PhotoFilterBar::saveAsSmartCollectionRequested, panel, [this]() { saveSmartCollection(0); });
    QObject::connect(filterBar, &PhotoFilterBar::expandedChanged, panel, [this]() { updateState(); });
    QObject::connect(model, &PhotoLibraryModel::loaded, panel, [this]() { updateState(); });
    QObject::connect(model, &PhotoLibraryModel::loadingChanged, panel, [this]() { updateState(); });
    sidebarPool.reset(new QThreadPool);
    sidebarPool->setMaxThreadCount(1);
    sidebarTimer = new QTimer(panel);
    sidebarTimer->setSingleShot(true);
    sidebarTimer->setInterval(0);
    QObject::connect(sidebarTimer, &QTimer::timeout, panel, [this]() { refreshSidebar(); });
    QObject::connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, panel, [this]() {
        updateState();
        loupeTimer->start();
        showSelectionMetadata();
    });
    auto onRowsChanged = [this]() {
        updateState();
        showSelectionMetadata();
    };
    QObject::connect(model, &QAbstractItemModel::rowsInserted, panel, onRowsChanged);
    QObject::connect(model, &QAbstractItemModel::rowsRemoved, panel, onRowsChanged);
    QObject::connect(model, &QAbstractItemModel::modelAboutToBeReset, panel, [this]() { holdSelection(); });
    QObject::connect(model, &QAbstractItemModel::modelReset, panel, [this, onRowsChanged]() {
        restoreSelection();
        onRowsChanged();
    });
    QObject::connect(model, &QAbstractItemModel::dataChanged, panel, [this]() {
        panel->setProperty("natronPhotoLibraryThumbsRequested", model->requestedThumbnailCount());
        panel->setProperty("natronPhotoLibraryThumbsLoaded", model->loadedThumbnailCount());
    });

    loupe.reset(new PhotoLoupe(gui));
    loupeTimer = new QTimer(panel);
    loupeTimer->setSingleShot(true);
    loupeTimer->setInterval(40);
    QObject::connect(loupeTimer, &QTimer::timeout, panel, [this]() { refreshLoupe(); });
    publishLoupe(QString());

    pollTimer = new QTimer(panel);
    pollTimer->setInterval(100);
    QObject::connect(pollTimer, &QTimer::timeout, panel, [this]() { pollJob(); });
    watcher = new QFutureWatcher<JobResult>(panel);
    QObject::connect(watcher, &QFutureWatcher<JobResult>::finished, panel, [this]() { finishJob(); });
    QObject::connect(cancel, &QPushButton::clicked, panel, [this]() {
        if (paste) {
            pasteStopped = true;
            cancel->setEnabled(false);
        } else if (shared) {
            shared->cancel.store(true);
            cancel->setEnabled(false);
        }
    });
}

void
PhotoLibraryPanel::Implementation::buildActions(QMenu* menu)
{
    actionNew = menu->addAction(tr("New Catalog..."), panel, &PhotoLibraryPanel::newCatalog);
    actionOpen = menu->addAction(tr("Open Catalog..."), panel, &PhotoLibraryPanel::openCatalog);
    menuRecent = menu->addMenu(tr("Open Recent Catalog"));
    QObject::connect(menuRecent, &QMenu::aboutToShow, panel, [this]() { rebuildRecentMenu(); });
    rebuildRecentMenu();
    menu->addSeparator();
    actionImport = menu->addAction(tr("Import Photos..."), panel, &PhotoLibraryPanel::importPhotos);
    actionRescan = menu->addAction(tr("Rescan"), panel, &PhotoLibraryPanel::rescan);
    actionRescan->setToolTip(tr("Brings the catalog in line with the disk: new files are added, files that are gone are marked missing. Rescans the selected folder, or every folder."));
    actionRelocate = menu->addAction(tr("Find Missing Folder..."), panel, &PhotoLibraryPanel::findMissingFolder);
    actionRelocate->setToolTip(tr("Points the folder selected in the sidebar, and its subfolders, at where it was moved to."));
    actionSave = menu->addAction(tr("Save Metadata to File"), panel, &PhotoLibraryPanel::saveMetadataToFile);
    actionSave->setToolTip(tr("Writes rating, pick, label and, for images, title, caption and keywords of the selected tiles to their XMP sidecars."));
    actionRead = menu->addAction(tr("Read Metadata from File"), panel, &PhotoLibraryPanel::readMetadataFromFile);
    actionRead->setToolTip(tr("Replaces the catalog's values for the selected tiles with those in their XMP sidecars."));
    menu->addSeparator();
    actionCopyMetadata = menu->addAction(tr("Copy Metadata"), panel, &PhotoLibraryPanel::copyMetadata);
    actionCopyMetadata->setToolTip(tr("Keeps the rating, pick, label, title, caption and keywords of the current tile for Paste Metadata."));
    actionPasteMetadata = menu->addAction(tr("Paste Metadata..."), panel, &PhotoLibraryPanel::pasteMetadata);
    actionPasteMetadata->setToolTip(tr("Applies the fields you pick from the copied metadata to the selected tiles."));
    actionSyncMetadata = menu->addAction(tr("Sync Metadata..."), panel, &PhotoLibraryPanel::syncMetadata);
    actionSyncMetadata->setToolTip(tr("Applies the fields you pick from the current tile to the other selected tiles."));
    menu->addSeparator();
    actionExport = menu->addAction(tr("Export..."), panel, [this]() { exportSelection(); });
    actionExport->setObjectName(QStringLiteral("photoLibraryExportAction"));
    actionExport->setToolTip(tr("Renders the selected tiles' takes to files through an export preset."));
    menu->addSeparator();
    actionOpenTake = menu->addAction(tr("Open Take"), panel, [this]() { openTileTake(); });
    actionOpenTake->setObjectName(QStringLiteral("photoLibraryOpenTakeAction"));
    actionOpenTake->setToolTip(tr("Opens the latest version of the current tile's take, or of an image's default take, as the project; an image without a take gets its main take first. Double-clicking a tile does the same."));
    actionNewTake = menu->addAction(tr("New Take..."), panel, [this]() { newTileTake(); });
    actionNewTake->setObjectName(QStringLiteral("photoLibraryNewTakeAction"));
    actionNewTake->setToolTip(tr("Asks for a take name and a Start From template, preselected to the Photo Default Template, then starts a take of the current tile's image from it and opens it as the project."));
    actionCopyDevelop = menu->addAction(withShortcut(tr("Copy Develop"), kCopyDevelopKey), panel, &PhotoLibraryPanel::copyDevelop);
    actionCopyDevelop->setObjectName(QStringLiteral("photoLibraryCopyDevelopAction"));
    actionCopyDevelop->setToolTip(tr("Keeps the latest version of the current tile's take for Paste Develop. A photo with no take gives the develop of the Photo Default Template, for that photo."));
    actionPasteDevelop = menu->addAction(withShortcut(tr("Paste Develop"), kPasteDevelopKey), panel, &PhotoLibraryPanel::pasteDevelop);
    actionPasteDevelop->setObjectName(QStringLiteral("photoLibraryPasteDevelopAction"));
    actionPasteDevelop->setToolTip(tr("Saves the copied develop as the next version of each selected tile's take, its Reads of the copied image pointing at the tile's own image. A tile without a take gets its first."));
    actionUndoPasteDevelop = menu->addAction(tr("Undo Paste Develop"), panel, &PhotoLibraryPanel::undoPasteDevelop);
    actionUndoPasteDevelop->setObjectName(QStringLiteral("photoLibraryUndoPasteDevelopAction"));
    actionUndoPasteDevelop->setToolTip(tr("Deletes the versions the last Paste Develop wrote, unless they were changed since, and puts their takes back as they were."));
    menu->addSeparator();
    actionBackgroundThumbnails = menu->addAction(tr("Background Thumbnails"));
    actionBackgroundThumbnails->setObjectName(QStringLiteral("photoLibraryBackgroundThumbnailsAction"));
    actionBackgroundThumbnails->setCheckable(true);
    actionBackgroundThumbnails->setToolTip(tr("Renders the thumbnails of takes that have none in the background, on one low-priority process, pausing while a viewer renders. The same setting as Photo Background Thumbnails in Preferences."));
    actionRegenerateThumbnails = menu->addAction(tr("Regenerate Thumbnails"), panel, [this]() { regenerateThumbnails(); });
    actionRegenerateThumbnails->setObjectName(QStringLiteral("photoLibraryRegenerateThumbnailsAction"));
    actionRegenerateThumbnails->setToolTip(tr("Discards the stored thumbnails of the selected tiles' takes, or of every listed tile when none is selected, and renders them again."));
    const SettingsPtr settings = appPTR->getCurrentSettings();
    actionBackgroundThumbnails->setChecked(settings->getPhotoBackgroundThumbnails());
    model->setBackgroundThumbnailsEnabled(settings->getPhotoBackgroundThumbnails());
    QObject::connect(actionBackgroundThumbnails, &QAction::triggered, panel, [this](bool checked) {
        // A cancel turns background thumbnails off without touching the preference, so checking
        // the action again may leave the preference unchanged and send no settingChanged.
        model->setBackgroundThumbnailsEnabled(checked);
        appPTR->getCurrentSettings()->setPhotoBackgroundThumbnails(checked);
    });
    QObject::connect(settings.get(), &Settings::settingChanged, panel, [this](KnobI* knob) {
        if (!knob || knob->getName() != "photoBackgroundThumbnails") {
            return;
        }
        const bool enabled = appPTR->getCurrentSettings()->getPhotoBackgroundThumbnails();
        actionBackgroundThumbnails->setChecked(enabled);
        model->setBackgroundThumbnailsEnabled(enabled);
    });
    QObject::connect(model, &PhotoLibraryModel::backgroundChanged, panel, [this]() { updateStatusText(); });
    QObject::connect(model, &PhotoLibraryModel::thumbnailWorkChanged, panel, [this]() { updateThumbnailTask(); });
    updateState();
    updateThumbnailTask();
}

// One task stands for the whole renderer child, so the user can see it running and stop it.
void
PhotoLibraryPanel::Implementation::updateThumbnailTask()
{
    if (!model->thumbnailWorkActive()) {
        endThumbnailTask();

        return;
    }
    if (!thumbnailTask) {
        ProgressPanel* progress = gui ? gui->getProgressPanel() : nullptr;
        if (!progress) {
            return;
        }
        thumbnailProgress = progress;
        thumbnailTask = progress->startStandaloneTask(tr("Stills Library Thumbnails"), QString());
        QObject::connect(thumbnailTask.get(), &ProgressTaskInfo::taskCanceled, panel, [this]() { onThumbnailTaskCanceled(); });
    }
    const int done = model->thumbnailWorkDone();
    const int total = std::max(done, model->thumbnailWorkTotal());
    thumbnailTask->setMessage(tr("%1 of %2 thumbnails").arg(done).arg(total));
    const double fraction = total > 0 ? static_cast<double>(done) / total : 0.;
    thumbnailTask->updateProgressBar(fraction, fraction);
    panel->setProperty("natronPhotoLibraryThumbnailTask", true);
}

void
PhotoLibraryPanel::Implementation::endThumbnailTask()
{
    panel->setProperty("natronPhotoLibraryThumbnailTask", false);
    ProgressTaskInfoPtr task;
    task.swap(thumbnailTask);
    if (!task) {
        return;
    }
    QObject::disconnect(task.get(), nullptr, panel, nullptr);
    if (thumbnailProgress) {
        thumbnailProgress->endStandaloneTask(task);
    }
}

// The preference is left as saved: the cancel holds for this session only.
void
PhotoLibraryPanel::Implementation::onThumbnailTaskCanceled()
{
    ProgressTaskInfoPtr task;
    task.swap(thumbnailTask);
    if (task) {
        QObject::disconnect(task.get(), nullptr, panel, nullptr);
    }
    panel->setProperty("natronPhotoLibraryThumbnailTask", false);
    {
        const QSignalBlocker blocker(actionBackgroundThumbnails);
        actionBackgroundThumbnails->setChecked(false);
    }
    model->cancelThumbnailWork();
    updateStatusText();
}

void
PhotoLibraryPanel::Implementation::regenerateThumbnails()
{
    if (!catalog || busy()) {
        return;
    }
    std::vector<int> rows;
    const QModelIndexList selected = view->selectionModel()->selectedIndexes();
    if (selected.isEmpty()) {
        rows.reserve(static_cast<size_t>(model->rowCount()));
        for (int row = 0; row < model->rowCount(); ++row) {
            rows.push_back(row);
        }
    } else {
        for (const QModelIndex& index : selected) {
            rows.push_back(index.row());
        }
    }
    const QRect viewport = view->viewport()->rect();
    model->regenerateThumbnails(rows, [this, viewport](int row) { return view->visualRect(model->index(row)).intersects(viewport); });
    updateStatusText();
}

void
PhotoLibraryPanel::Implementation::updateStatusText()
{
    if (!catalog || busy()) {
        return;
    }
    const int remaining = model->backgroundRemaining();
    if (!message.isEmpty()) {
        status->setText(remaining > 0 ? tr("%1 \u00b7 Thumbnails: %2 left").arg(message).arg(remaining) : message);
        return;
    }
    status->setText(remaining > 0 ? tr("Thumbnails: %1 left").arg(remaining) : tr("%1 items").arg(model->rowCount()));
}

void
PhotoLibraryPanel::Implementation::rebuildRecentMenu()
{
    menuRecent->clear();
    const QStringList recent = QSettings().value(QString::fromUtf8(kRecentKey)).toStringList();
    for (const QString& path : recent) {
        QAction* action = menuRecent->addAction(path);
        QObject::connect(action, &QAction::triggered, panel, [this, path]() {
            if (busy()) {
                return;
            }
            const std::string error = panel->openCatalogFile(path, false);
            if (!error.empty()) {
                showError(fromStd(error));

                return;
            }
            gui->ensurePhotoLibraryVisible();
        });
    }
    menuRecent->setEnabled(!recent.isEmpty());
}

void
PhotoLibraryPanel::Implementation::rememberCatalog(const QString& path)
{
    QSettings settings;
    QStringList recent = settings.value(QString::fromUtf8(kRecentKey)).toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > kMaxRecentCatalogs) {
        recent.removeLast();
    }
    settings.setValue(QString::fromUtf8(kRecentKey), recent);
    settings.setValue(QString::fromUtf8(kLastKey), path);
    if (menuRecent) {
        rebuildRecentMenu();
    }
}

void
PhotoLibraryPanel::Implementation::rebuildFolders()
{
    const std::int64_t wanted = selectedFolder;
    folderModel->clear();
    if (!catalog) {
        return;
    }
    std::vector<PhotoCatalog::FolderRow> rows;
    const std::string error = catalog->listFolders(&rows);
    if (!error.empty()) {
        showError(fromStd(error));

        return;
    }
    QStandardItem* all = new QStandardItem(tr("All Photos"));
    all->setData(QVariant::fromValue<qlonglong>(0), kFolderIdRole);
    folderModel->appendRow(all);
    std::map<std::int64_t, QStandardItem*> byId;
    QStandardItem* restore = all;
    for (const PhotoCatalog::FolderRow& row : rows) {
        const QString path = fromStd(row.path);
        QStandardItem* parent = all;
        auto it = byId.find(row.parentId);
        if (row.parentId != 0 && it != byId.end()) {
            parent = it->second;
        }
        QStandardItem* item = new QStandardItem(parent == all ? path : QFileInfo(path).fileName());
        item->setToolTip(path);
        item->setData(QVariant::fromValue<qlonglong>(row.id), kFolderIdRole);
        parent->appendRow(item);
        byId[row.id] = item;
        if (row.id == wanted) {
            restore = item;
        }
    }
    folders->expandAll();
    if (model->scope().kind == PhotoCatalog::QueryScope::Kind::eCollection) {
        selectedFolder = 0;
        return;
    }
    QSignalBlocker blocker(folders->selectionModel());
    folders->setCurrentIndex(restore->index());
    selectedFolder = restore->data(kFolderIdRole).toLongLong();
    blocker.unblock();
    if (selectedFolder != wanted) {
        model->setFolderFilter(selectedFolder, true);
    }
}

QTreeView*
PhotoLibraryPanel::Implementation::addSidebarSection(QSplitter* sidebar, const QString& title, const QString& objectName, QStandardItemModel* items, QToolButton* button)
{
    QWidget* section = new QWidget(sidebar);
    QVBoxLayout* layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 2, 0, 0);
    layout->setSpacing(1);
    QHBoxLayout* header = new QHBoxLayout();
    header->setContentsMargins(4, 0, 0, 0);
    QLabel* label = new QLabel(title, section);
    QFont font = label->font();
    font.setBold(true);
    label->setFont(font);
    header->addWidget(label);
    header->addStretch();
    if (button) {
        header->addWidget(button);
    }
    layout->addLayout(header);
    QTreeView* tree = new QTreeView(section);
    tree->setObjectName(objectName);
    tree->setModel(items);
    tree->setHeaderHidden(true);
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(tree, 1);
    sidebar->addWidget(section);

    return tree;
}

void
PhotoLibraryPanel::Implementation::subscribeTo(PhotoCatalog* next)
{
    QTimer* timer = sidebarTimer;
    subscription.subscribe(
        next,
        [](const PhotoCatalog::Change& change) { return change.kind == PhotoCatalog::ItemKind::eCollection || (change.fields & PhotoCatalog::eFieldKeywords) != 0; },
        [timer](const PhotoCatalog::Change&) { timer->start(kSidebarDebounceMs); });
}

void
PhotoLibraryPanel::Implementation::releaseAppCatalog()
{
    const AppInstancePtr app = catalogApp.lock();
    if (app && catalog && app->getPhotoCatalog() == catalog) {
        app->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
    }
    catalogApp.reset();
}

const PhotoCatalog::CollectionRow*
PhotoLibraryPanel::Implementation::collectionRow(std::int64_t id) const
{
    for (const PhotoCatalog::CollectionRow& row : collectionRows) {
        if (row.id == id) {
            return &row;
        }
    }

    return nullptr;
}

QString
PhotoLibraryPanel::Implementation::collectionPath(std::int64_t id) const
{
    QStringList names;
    const PhotoCatalog::CollectionRow* row = collectionRow(id);
    for (std::size_t guard = 0; row && guard <= collectionRows.size(); ++guard) {
        names.push_front(fromStd(row->name));
        row = row->parentId != 0 ? collectionRow(row->parentId) : nullptr;
    }

    return names.join(QStringLiteral(" > "));
}

bool
PhotoLibraryPanel::Implementation::isNestedIn(std::int64_t id, std::int64_t ancestor) const
{
    const PhotoCatalog::CollectionRow* row = collectionRow(id);
    for (std::size_t guard = 0; row && guard <= collectionRows.size(); ++guard) {
        if (row->id == ancestor) {
            return true;
        }
        row = row->parentId != 0 ? collectionRow(row->parentId) : nullptr;
    }

    return false;
}

std::vector<std::pair<QString, std::int64_t>>
PhotoLibraryPanel::Implementation::collectionsOfKind(PhotoCatalog::CollectionKind kind) const
{
    std::vector<std::pair<QString, std::int64_t>> out;
    for (const PhotoCatalog::CollectionRow& row : collectionRows) {
        if (row.kind == kind) {
            out.emplace_back(collectionPath(row.id), row.id);
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return QString::localeAwareCompare(a.first, b.first) < 0; });

    return out;
}

std::int64_t
PhotoLibraryPanel::Implementation::manualCollectionAt(const QPoint& pos) const
{
    const QModelIndex index = collections->indexAt(pos);
    if (!index.isValid() || static_cast<PhotoCatalog::CollectionKind>(index.data(kCollectionKindRole).toInt()) != PhotoCatalog::CollectionKind::eManual) {
        return 0;
    }

    return index.data(kCollectionIdRole).toLongLong();
}

void
PhotoLibraryPanel::Implementation::refreshSidebar()
{
    sidebarTimer->stop();
    if (!catalog) {
        stopSidebar();
        rebuildCollections({});
        filterBar->setChoices({}, {}, {});
        return;
    }
    if (busy()) {
        // finishJob() refreshes once the job lets go of the catalog.
        return;
    }
    if (sidebarWatcher) {
        // Its lists may predate the edit that asked for this refresh: stop it and read again.
        sidebarCancel->store(true);
        catalog->wakePreemptibleReads();
        sidebarQueued = true;
        return;
    }
    sidebarQueued = false;
    sidebarCancel = std::make_shared<std::atomic<bool>>(false);
    QFutureWatcher<SidebarListsPtr>* watcher = new QFutureWatcher<SidebarListsPtr>(panel);
    sidebarWatcher = watcher;
    model->holdThumbnailReads(true);
    QObject::connect(watcher, &QFutureWatcher<SidebarListsPtr>::finished, panel, [this, watcher]() { finishSidebar(watcher); });
    watcher->setFuture(QtConcurrent::run(sidebarPool.get(), &readSidebarLists, catalog.get(), sidebarCancel));
}

void
PhotoLibraryPanel::Implementation::stopSidebar()
{
    sidebarTimer->stop();
    sidebarQueued = false;
    if (sidebarWatcher) {
        sidebarCancel->store(true);
        if (catalog) {
            catalog->wakePreemptibleReads();
        }
        sidebarWatcher->waitForFinished();
        sidebarWatcher->disconnect(panel);
        sidebarWatcher->deleteLater();
        sidebarWatcher = nullptr;
    }
    model->holdThumbnailReads(false);
}

void
PhotoLibraryPanel::Implementation::finishSidebar(QFutureWatcher<SidebarListsPtr>* finished)
{
    finished->deleteLater();
    if (finished != sidebarWatcher) {
        return;
    }
    sidebarWatcher = nullptr;
    model->holdThumbnailReads(false);
    const SidebarListsPtr lists = finished->result();
    if (sidebarQueued || lists->interrupted) {
        refreshSidebar();
        return;
    }
    const std::string busyText = PhotoCatalog::busyError();
    if (lists->collectionsError == busyText || lists->choicesError == busyText) {
        sidebarTimer->start(kSidebarRetryMs);
    }
    if (lists->choicesError.empty()) {
        filterBar->setChoices(lists->cameras, lists->lenses, lists->keywords);
    }
    if (lists->collectionsError.empty()) {
        rebuildCollections(std::move(lists->collections));
    } else if (lists->collectionsError != busyText) {
        showMessage(fromStd(lists->collectionsError));
    }
}

void
PhotoLibraryPanel::Implementation::rebuildCollections(std::vector<PhotoCatalog::CollectionRow> rows)
{
    if (!catalog) {
        collectionRows.clear();
        collectionModel->clear();
        smartModel->clear();
        panel->setProperty("natronPhotoLibraryCollections", QStringList());
        panel->setProperty("natronPhotoLibraryCollectionWarnings", QStringList());
        return;
    }
    collectionRows = std::move(rows);

    std::map<std::int64_t, std::vector<const PhotoCatalog::CollectionRow*>> children;
    std::set<std::int64_t> setsWithSmart;
    QStringList listing;
    QStringList warnings;
    for (const PhotoCatalog::CollectionRow& row : collectionRows) {
        children[row.parentId].push_back(&row);
        listing.push_back(QStringLiteral("%1 %2 %3 %4").arg(collectionKindText(row.kind)).arg(row.id).arg(row.parentId).arg(fromStd(row.name)));
        if (row.kind == PhotoCatalog::CollectionKind::eSmart) {
            if (row.unknownKeywords) {
                warnings.push_back(fromStd(row.name));
            }
            const PhotoCatalog::CollectionRow* up = row.parentId != 0 ? collectionRow(row.parentId) : nullptr;
            for (std::size_t guard = 0; up && guard <= collectionRows.size(); ++guard) {
                setsWithSmart.insert(up->id);
                up = up->parentId != 0 ? collectionRow(up->parentId) : nullptr;
            }
        }
    }

    const QStyle* style = panel->style();
    const QIcon setIcon = style->standardIcon(QStyle::SP_DirIcon);
    const QIcon warningIcon = style->standardIcon(QStyle::SP_MessageBoxWarning);
    auto makeItem = [&](const PhotoCatalog::CollectionRow& row) {
        QStandardItem* item = new QStandardItem(fromStd(row.name));
        item->setData(QVariant::fromValue<qlonglong>(row.id), kCollectionIdRole);
        item->setData(static_cast<int>(row.kind), kCollectionKindRole);
        if (row.kind == PhotoCatalog::CollectionKind::eSet) {
            item->setIcon(setIcon);
            item->setFlags(Qt::ItemIsEnabled);
        } else if (row.kind == PhotoCatalog::CollectionKind::eManual) {
            item->setText(tr("%1 (%2)").arg(fromStd(row.name)).arg(row.imageCount));
            item->setToolTip(tr("%n image(s)", "", row.imageCount));
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        } else {
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            if (row.unknownKeywords) {
                item->setIcon(warningIcon);
                item->setToolTip(tr("The filter names keywords the catalog no longer has; those terms match no image."));
            }
        }
        return item;
    };
    std::function<void(QStandardItem*, std::int64_t, bool)> fill = [&](QStandardItem* parent, std::int64_t parentId, bool smart) {
        const auto found = children.find(parentId);
        if (found == children.end()) {
            return;
        }
        for (const PhotoCatalog::CollectionRow* row : found->second) {
            const bool isSet = row->kind == PhotoCatalog::CollectionKind::eSet;
            const bool wanted = smart ? (row->kind == PhotoCatalog::CollectionKind::eSmart || (isSet && setsWithSmart.count(row->id)))
                                      : row->kind != PhotoCatalog::CollectionKind::eSmart;
            if (!wanted) {
                continue;
            }
            QStandardItem* item = makeItem(*row);
            parent->appendRow(item);
            if (isSet) {
                fill(item, row->id, smart);
            }
        }
    };

    const PhotoCatalog::QueryScope& scope = model->scope();
    const bool showingCollection = scope.kind == PhotoCatalog::QueryScope::Kind::eCollection;
    {
        QSignalBlocker collectionsBlocker(collections->selectionModel());
        QSignalBlocker smartBlocker(smartCollections->selectionModel());
        collectionModel->clear();
        smartModel->clear();
        fill(collectionModel->invisibleRootItem(), 0, false);
        fill(smartModel->invisibleRootItem(), 0, true);
        collections->expandAll();
        smartCollections->expandAll();
    }
    panel->setProperty("natronPhotoLibraryCollections", listing);
    panel->setProperty("natronPhotoLibraryCollectionWarnings", warnings);
    if (!showingCollection) {
        return;
    }
    const PhotoCatalog::CollectionRow* shown = collectionRow(scope.id);
    if (!shown) {
        QSignalBlocker blocker(folders->selectionModel());
        if (folderModel->rowCount() > 0) {
            folders->setCurrentIndex(folderModel->index(0, 0));
        }
        blocker.unblock();
        showScope(PhotoCatalog::QueryScope(), folders);
        return;
    }
    QTreeView* tree = shown->kind == PhotoCatalog::CollectionKind::eSmart ? smartCollections : collections;
    QStandardItemModel* items = tree == smartCollections ? smartModel : collectionModel;
    const QModelIndexList match = items->match(items->index(0, 0), kCollectionIdRole, QVariant::fromValue<qlonglong>(shown->id), 1, Qt::MatchExactly | Qt::MatchRecursive);
    if (!match.isEmpty()) {
        QSignalBlocker blocker(tree->selectionModel());
        tree->setCurrentIndex(match.front());
    }
}

void
PhotoLibraryPanel::Implementation::showScope(const PhotoCatalog::QueryScope& scope, QTreeView* from)
{
    for (QTreeView* tree : { folders, collections, smartCollections }) {
        if (tree != from) {
            QSignalBlocker blocker(tree->selectionModel());
            tree->selectionModel()->clear();
            tree->viewport()->update();
        }
    }
    selectedFolder = scope.kind == PhotoCatalog::QueryScope::Kind::eFolder ? scope.id : 0;
    message.clear();
    model->setScope(scope);
    updateState();
}

std::vector<std::int64_t>
PhotoLibraryPanel::Implementation::selectedImageIds() const
{
    std::set<std::int64_t> ids;
    const QModelIndexList indexes = view->selectionModel()->selectedIndexes();
    for (const QModelIndex& index : indexes) {
        ids.insert(index.data(PhotoLibraryModel::ImageIdRole).toLongLong());
    }

    return std::vector<std::int64_t>(ids.begin(), ids.end());
}

bool
PhotoLibraryPanel::Implementation::askName(const QString& title, const QString& label, const QString& initial, QString* name)
{
    QInputDialog dialog(panel);
    dialog.setObjectName(QStringLiteral("PhotoCollectionNameDialog"));
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setWindowTitle(title);
    dialog.setLabelText(label);
    dialog.setTextValue(initial);
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    *name = dialog.textValue().trimmed();

    return !name->isEmpty();
}

bool
PhotoLibraryPanel::Implementation::succeeded(const std::string& error)
{
    if (error.empty()) {
        return true;
    }
    if (error == PhotoCatalog::busyError()) {
        showMessage(tr("The catalog is busy; try again when the running job finishes."));
    } else {
        showError(fromStd(error));
    }

    return false;
}

void
PhotoLibraryPanel::Implementation::createCollection(std::int64_t parentId, PhotoCatalog::CollectionKind kind)
{
    if (!catalog || busy()) {
        return;
    }
    const bool set = kind == PhotoCatalog::CollectionKind::eSet;
    QString name;
    if (!askName(set ? tr("New Collection Set") : tr("New Collection"), set ? tr("Set name:") : tr("Collection name:"), QString(), &name)) {
        return;
    }
    if (succeeded(catalog->createCollection(parentId, name.toStdString(), kind))) {
        showMessage(set ? tr("Collection set %1 created").arg(name) : tr("Collection %1 created").arg(name));
    }
}

void
PhotoLibraryPanel::Implementation::saveSmartCollection(std::int64_t parentId)
{
    if (!catalog || busy()) {
        return;
    }
    const PhotoFilter filter = filterBar->filter();
    QString name;
    if (!askName(tr("Save as Smart Collection"), tr("Smart collection name:"), QString(), &name)) {
        return;
    }
    if (succeeded(catalog->createSmartCollection(parentId, name.toStdString(), filter))) {
        showMessage(tr("Smart collection %1 saved").arg(name));
    }
}

void
PhotoLibraryPanel::Implementation::renameCollection(std::int64_t id)
{
    const PhotoCatalog::CollectionRow* row = collectionRow(id);
    if (!catalog || busy() || !row) {
        return;
    }
    QString name;
    if (!askName(tr("Rename"), tr("New name:"), fromStd(row->name), &name)) {
        return;
    }
    succeeded(catalog->renameCollection(id, name.toStdString()));
}

void
PhotoLibraryPanel::Implementation::deleteCollection(std::int64_t id)
{
    const PhotoCatalog::CollectionRow* row = collectionRow(id);
    if (!catalog || busy() || !row) {
        return;
    }
    const QString name = fromStd(row->name);
    QMessageBox box(QMessageBox::Question, tr("Delete"),
                    row->kind == PhotoCatalog::CollectionKind::eSet ? tr("Delete the set %1 and everything in it? The images stay in the catalog.").arg(name)
                                                                    : tr("Delete %1? The images stay in the catalog.").arg(name),
                    QMessageBox::Yes | QMessageBox::Cancel, panel);
    box.setObjectName(QStringLiteral("PhotoCollectionDeleteDialog"));
    if (box.exec() != QMessageBox::Yes) {
        return;
    }
    succeeded(catalog->deleteCollection(id));
}

void
PhotoLibraryPanel::Implementation::moveCollection(std::int64_t id, std::int64_t parentId)
{
    if (!catalog || busy()) {
        return;
    }
    succeeded(catalog->moveCollection(id, parentId));
}

void
PhotoLibraryPanel::Implementation::changeMembers(std::int64_t id, bool add, const std::vector<std::int64_t>& imageIds)
{
    if (!catalog || busy() || imageIds.empty()) {
        return;
    }
    const std::string error = add ? catalog->addToCollection(id, imageIds) : catalog->removeFromCollection(id, imageIds);
    if (!succeeded(error)) {
        return;
    }
    const QString name = collectionPath(id);
    const int n = static_cast<int>(imageIds.size());
    showMessage(add ? tr("%n image(s) added to %1", "", n).arg(name) : tr("%n image(s) removed from %1", "", n).arg(name));
}

void
PhotoLibraryPanel::Implementation::showCollectionMenu(QTreeView* tree, const QPoint& pos)
{
    if (!catalog || busy()) {
        return;
    }
    const QModelIndex index = tree->indexAt(pos);
    const PhotoCatalog::CollectionRow* row = index.isValid() ? collectionRow(index.data(kCollectionIdRole).toLongLong()) : nullptr;
    const std::int64_t parentForNew = !row ? 0 : row->kind == PhotoCatalog::CollectionKind::eSet ? row->id
                                                                                                 : row->parentId;
    const QString where = parentForNew != 0 ? tr(" in %1").arg(collectionPath(parentForNew)) : QString();

    QMenu menu(tree);
    menu.setObjectName(QStringLiteral("photoLibraryCollectionMenu"));
    menu.addAction(tr("New Collection%1...").arg(where), panel, [this, parentForNew]() { createCollection(parentForNew, PhotoCatalog::CollectionKind::eManual); });
    menu.addAction(tr("New Collection Set%1...").arg(where), panel, [this, parentForNew]() { createCollection(parentForNew, PhotoCatalog::CollectionKind::eSet); });
    menu.addAction(tr("Save Current Filter as Smart Collection%1...").arg(where), panel, [this, parentForNew]() { saveSmartCollection(parentForNew); });
    if (row) {
        const std::int64_t id = row->id;
        menu.addSeparator();
        if (row->kind == PhotoCatalog::CollectionKind::eManual) {
            const bool selected = view->selectionModel()->hasSelection();
            menu.addAction(tr("Add Selected Tiles"), panel, [this, id]() { changeMembers(id, true, selectedImageIds()); })->setEnabled(selected);
            menu.addAction(tr("Remove Selected Tiles"), panel, [this, id]() { changeMembers(id, false, selectedImageIds()); })->setEnabled(selected);
            menu.addSeparator();
        } else if (row->kind == PhotoCatalog::CollectionKind::eSmart) {
            menu.addAction(tr("Load Filter into Filter Bar"), panel, [this, id]() {
                PhotoFilter filter;
                if (succeeded(catalog->smartFilter(id, &filter))) {
                    filterBar->setFilter(filter);
                    filterBar->setExpanded(true);
                }
            });
            menu.addAction(tr("Replace Filter with Current Filter"), panel, [this, id]() { succeeded(catalog->setSmartFilter(id, filterBar->filter())); });
            menu.addSeparator();
        }
        menu.addAction(tr("Rename..."), panel, [this, id]() { renameCollection(id); });
        QMenu* move = menu.addMenu(tr("Move To"));
        move->setObjectName(QStringLiteral("photoLibraryMoveCollectionMenu"));
        move->addAction(tr("Top Level"), panel, [this, id]() { moveCollection(id, 0); })->setEnabled(row->parentId != 0);
        for (const auto& entry : collectionsOfKind(PhotoCatalog::CollectionKind::eSet)) {
            const std::int64_t setId = entry.second;
            if (isNestedIn(setId, id)) {
                continue;
            }
            move->addAction(entry.first, panel, [this, id, setId]() { moveCollection(id, setId); })->setEnabled(setId != row->parentId);
        }
        menu.addAction(tr("Delete..."), panel, [this, id]() { deleteCollection(id); });
    }
    menu.exec(tree->viewport()->mapToGlobal(pos));
}

void
PhotoLibraryPanel::Implementation::showMessage(const QString& text)
{
    message = text;
    panel->setProperty("natronPhotoLibraryMessage", text);
    status->setText(text);
    updateStatusText();
}

void
PhotoLibraryPanel::Implementation::showError(const QString& text)
{
    showMessage(text);
    Notifications::error(tr("Library").toStdString(), text.toStdString());
}

void
PhotoLibraryPanel::Implementation::updateState()
{
    const bool open = catalog != nullptr;
    const bool idle = !busy();
    stack->setCurrentIndex(open ? 1 : 0);
    if (metadata) {
        metadata->setLocked(!idle);
    }
    folders->setEnabled(idle);
    collections->setEnabled(idle);
    smartCollections->setEnabled(idle);
    newCollection->setEnabled(open && idle);
    newSmartCollection->setEnabled(open && idle);
    filterBar->setEnabled(open && idle);
    const bool exportable = open && idle && view->selectionModel()->hasSelection();
    if (exportButton) {
        exportButton->setEnabled(exportable);
    }
    if (actionNew) {
        actionNew->setEnabled(idle);
        actionOpen->setEnabled(idle);
        menuRecent->menuAction()->setEnabled(idle && !menuRecent->isEmpty());
        actionImport->setEnabled(open && idle);
        actionRescan->setEnabled(open && idle);
        actionRelocate->setEnabled(open && idle && selectedFolder != 0);
        const bool selected = open && idle && view->selectionModel()->hasSelection();
        actionSave->setEnabled(selected);
        actionRead->setEnabled(selected);
        actionCopyMetadata->setEnabled(selected);
        actionPasteMetadata->setEnabled(selected && metadataCopied);
        actionSyncMetadata->setEnabled(selected && view->selectionModel()->selectedIndexes().size() > 1);
        actionExport->setEnabled(exportable);
        actionOpenTake->setEnabled(selected);
        actionNewTake->setEnabled(selected);
        actionCopyDevelop->setEnabled(selected);
        actionPasteDevelop->setEnabled(selected && !copiedDevelop.empty());
        actionUndoPasteDevelop->setEnabled(open && idle && lastPaste != nullptr);
        actionRegenerateThumbnails->setEnabled(open && idle);
    }
    panel->setProperty("natronPhotoLibraryCanUndoPaste", open && idle && lastPaste != nullptr);
    panel->setProperty("natronPhotoLibraryCatalog", catalog ? fromStd(catalog->path()) : QString());
    panel->setProperty("natronPhotoLibraryRows", model->rowCount());
    panel->setProperty("natronPhotoLibraryBusy", !idle);
    panel->setProperty("natronPhotoLibraryLoading", model->isLoading());
    panel->setProperty("natronPhotoLibraryThumbsRequested", model->requestedThumbnailCount());
    panel->setProperty("natronPhotoLibraryThumbsLoaded", model->loadedThumbnailCount());
    panel->setProperty("natronPhotoLibraryFilter", fromStd(model->filter().toJson()));
    panel->setProperty("natronPhotoLibraryScope", scopeText(model->scope()));
    panel->setProperty("natronPhotoLibraryUnknownKeywords", model->unknownKeywords());
    panel->setProperty("natronPhotoLibraryFilterBarOpen", filterBar->isExpanded());
    QStringList unknown;
    for (const QString& path : model->unknownKeywords()) {
        unknown.push_back(path.split(QLatin1Char('|'), Qt::SkipEmptyParts).join(QStringLiteral(" > ")));
    }
    filterBar->setWarning(unknown.isEmpty() ? QString() : tr("Not in the catalog, so matching no image: %1").arg(unknown.join(QStringLiteral(", "))));
    updateStatusText();
}

bool
PhotoLibraryPanel::Implementation::askCatalogPath(bool create, QString* path)
{
    QFileDialog dialog(panel, create ? tr("New Catalog") : tr("Open Catalog"));
    dialog.setObjectName(QStringLiteral("PhotoCatalogDialog"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setNameFilter(catalogFilter());
    dialog.setDefaultSuffix(fromStd(PhotoCatalog::extension()).mid(1));
    dialog.setAcceptMode(create ? QFileDialog::AcceptSave : QFileDialog::AcceptOpen);
    dialog.setFileMode(create ? QFileDialog::AnyFile : QFileDialog::ExistingFile);
    const QString last = QSettings().value(QString::fromUtf8(kLastKey)).toString();
    dialog.setDirectory(last.isEmpty() ? QDir::homePath() : QFileInfo(last).absolutePath());
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) {
        return false;
    }
    *path = dialog.selectedFiles().front();

    return true;
}

void
PhotoLibraryPanel::Implementation::selection(std::vector<std::int64_t>* imageIds, std::vector<std::int64_t>* takeIds) const
{
    std::set<std::int64_t> images;
    std::set<std::int64_t> takes;
    const QModelIndexList indexes = view->selectionModel()->selectedIndexes();
    for (const QModelIndex& index : indexes) {
        const std::int64_t takeId = index.data(PhotoLibraryModel::TakeIdRole).toLongLong();
        if (takeId >= 0) {
            takes.insert(takeId);
        } else {
            images.insert(index.data(PhotoLibraryModel::ImageIdRole).toLongLong());
        }
    }
    imageIds->assign(images.begin(), images.end());
    takeIds->assign(takes.begin(), takes.end());
}

void
PhotoLibraryPanel::Implementation::exportSelection()
{
    if (!catalog || busy() || !view->selectionModel()->hasSelection()) {
        return;
    }
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    // Takes are read from the catalog as the edits typed into the metadata pane leave it.
    // The ids belong to this catalog, which another may have replaced by the time this runs.
    const std::weak_ptr<PhotoCatalog> origin = catalog;
    metadata->whenWritten([this, imageIds, takeIds, origin]() {
        if (!catalog || (catalog != origin.lock()) || busy()) {
            return;
        }
        std::vector<PhotoExportItem> items;
        std::vector<std::string> skipped;
        const std::string error = resolveExportItems(*catalog, imageIds, takeIds, &items, &skipped);
        if (!error.empty()) {
            showError(fromStd(error));

            return;
        }
        PhotoExportDialog* dialog = new PhotoExportDialog(items, skipped, panel);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        QObject::connect(dialog, &QDialog::accepted, panel, [this, dialog, items, skipped]() {
            exportQueue->enqueue(items, dialog->preset(), skipped);
        });
        dialog->open();
    });
}

void
PhotoLibraryPanel::Implementation::showSelectionMetadata()
{
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    metadata->setSelection(imageIds, takeIds);
}

void
PhotoLibraryPanel::Implementation::holdSelection()
{
    selection(&heldImages, &heldTakes);
    const QModelIndex current = view->currentIndex();
    heldCurrentImage = current.isValid() ? current.data(PhotoLibraryModel::ImageIdRole).toLongLong() : -1;
    heldCurrentTake = current.isValid() ? current.data(PhotoLibraryModel::TakeIdRole).toLongLong() : -1;
}

void
PhotoLibraryPanel::Implementation::restoreSelection()
{
    std::vector<int> rows;
    for (std::int64_t id : heldImages) {
        const int row = model->rowOfImage(id);
        if (row >= 0) {
            rows.push_back(row);
        }
    }
    for (std::int64_t id : heldTakes) {
        const int row = model->rowOfTake(id);
        if (row >= 0) {
            rows.push_back(row);
        }
    }
    int current = -1;
    if (heldCurrentTake >= 0) {
        current = model->rowOfTake(heldCurrentTake);
    } else if (heldCurrentImage >= 0) {
        current = model->rowOfImage(heldCurrentImage);
    }
    heldImages.clear();
    heldTakes.clear();
    heldCurrentImage = -1;
    heldCurrentTake = -1;
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    // One selection of contiguous ranges, so thousands of tiles change it once, not once each.
    QItemSelection kept;
    for (std::size_t first = 0; first < rows.size();) {
        std::size_t last = first;
        while (last + 1 < rows.size() && rows[last + 1] == rows[last] + 1) {
            ++last;
        }
        kept.select(model->index(rows[first]), model->index(rows[last]));
        first = last + 1;
    }
    if (current >= 0) {
        view->selectionModel()->setCurrentIndex(model->index(current), QItemSelectionModel::NoUpdate);
    }
    if (!kept.isEmpty()) {
        view->selectionModel()->select(kept, QItemSelectionModel::Select);
    }
}

QModelIndex
PhotoLibraryPanel::Implementation::currentTile() const
{
    const QModelIndex index = view->currentIndex();
    if (index.isValid() && view->selectionModel()->isSelected(index)) {
        return index;
    }
    const QModelIndexList selected = view->selectionModel()->selectedIndexes();

    return selected.isEmpty() ? QModelIndex() : selected.front();
}

bool
PhotoLibraryPanel::Implementation::sourceTile(PhotoCatalog::ItemKind* kind, std::int64_t* id, QString* name) const
{
    return tileAt(currentTile(), kind, id, name);
}

bool
PhotoLibraryPanel::Implementation::tileAt(const QModelIndex& index, PhotoCatalog::ItemKind* kind, std::int64_t* id, QString* name)
{
    if (!index.isValid()) {
        return false;
    }
    const std::int64_t takeId = index.data(PhotoLibraryModel::TakeIdRole).toLongLong();
    *kind = takeId >= 0 ? PhotoCatalog::ItemKind::eTake : PhotoCatalog::ItemKind::eImage;
    *id = takeId >= 0 ? takeId : index.data(PhotoLibraryModel::ImageIdRole).toLongLong();
    *name = index.data(PhotoLibraryModel::FileNameRole).toString();
    if (takeId >= 0) {
        const QString take = index.data(PhotoLibraryModel::TakeNameRole).toString();
        *name += QStringLiteral(" (%1)").arg(take.isEmpty() ? tr("main") : take);
    }

    return true;
}

bool
PhotoLibraryPanel::Implementation::pickFields(const QString& title, const QString& intro, const QString& applyText,
                                              const PhotoCatalog::MetadataFields& fields, const char* settingsKey, unsigned* mask)
{
    QSettings settings;
    const unsigned all = PhotoMetadataSyncDialog::allFields();
    const unsigned last = settings.value(QString::fromUtf8(settingsKey), all).toUInt() & all;
    PhotoMetadataSyncDialog dialog(title, intro, applyText, fields, last != 0 ? last : all, panel);
    if (dialog.exec() != QDialog::Accepted || dialog.fields() == 0) {
        return false;
    }
    *mask = dialog.fields();
    settings.setValue(QString::fromUtf8(settingsKey), *mask);

    return true;
}

void
PhotoLibraryPanel::Implementation::copyMetadata()
{
    if (catalog && !busy()) {
        // The tile's title, caption or keywords may still be on their way from the metadata pane.
        metadata->whenWritten([this]() { copyWrittenMetadata(); });
    }
}

void
PhotoLibraryPanel::Implementation::copyWrittenMetadata()
{
    PhotoCatalog::ItemKind kind = PhotoCatalog::ItemKind::eImage;
    std::int64_t id = 0;
    QString name;
    if (!catalog || busy() || !sourceTile(&kind, &id, &name)) {
        return;
    }
    PhotoCatalog::MetadataFields fields;
    bool found = false;
    if (!succeeded(catalog->metadataOf(kind, id, &fields, &found))) {
        return;
    }
    if (!found) {
        showError(tr("%1 is no longer in the catalog.").arg(name));
        return;
    }
    copiedMetadata = fields;
    copiedFrom = name;
    metadataCopied = true;
    panel->setProperty("natronPhotoLibraryCopiedMetadata", copiedFrom);
    showMessage(tr("Copied the metadata of %1").arg(name));
    updateState();
}

void
PhotoLibraryPanel::Implementation::pasteMetadata()
{
    if (!catalog || busy() || !metadataCopied) {
        return;
    }
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    const int count = static_cast<int>(imageIds.size() + takeIds.size());
    if (count == 0) {
        return;
    }
    unsigned mask = 0;
    if (!pickFields(tr("Paste Metadata"), tr("Paste the metadata copied from %1 onto %n selected tile(s):", nullptr, count).arg(copiedFrom),
                    tr("Paste"), copiedMetadata, kPasteFieldsKey, &mask)) {
        return;
    }
    applyMetadataJob(tr("Pasting metadata..."), imageIds, takeIds, copiedMetadata, mask, tr("Pasted metadata onto %n tile(s)", nullptr, count));
}

void
PhotoLibraryPanel::Implementation::applyMetadataJob(const QString& label, const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds,
                                                    const PhotoCatalog::MetadataFields& fields, unsigned mask, const QString& summary)
{
    PhotoCatalog* target = catalog.get();
    startJob(label, false, [target, imageIds, takeIds, fields, mask, summary](const std::shared_ptr<JobShared>&, PhotoCatalog::ImportLease& lease) {
        JobResult out;
        out.error = fromStd(target->applyMetadata(imageIds, takeIds, fields, mask, lease));
        out.summary = summary;

        return out;
    });
}

void
PhotoLibraryPanel::Implementation::syncMetadata()
{
    if (catalog && !busy()) {
        // The source tile's title, caption or keywords may still be on their way from the
        // metadata pane.
        metadata->whenWritten([this]() { syncWrittenMetadata(); });
    }
}

void
PhotoLibraryPanel::Implementation::syncWrittenMetadata()
{
    PhotoCatalog::ItemKind kind = PhotoCatalog::ItemKind::eImage;
    std::int64_t id = 0;
    QString name;
    if (!catalog || busy() || !sourceTile(&kind, &id, &name)) {
        return;
    }
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    std::vector<std::int64_t>& own = kind == PhotoCatalog::ItemKind::eTake ? takeIds : imageIds;
    own.erase(std::remove(own.begin(), own.end(), id), own.end());
    const int count = static_cast<int>(imageIds.size() + takeIds.size());
    if (count == 0) {
        showMessage(tr("Select the tiles to sync as well as the one to sync from."));
        return;
    }
    PhotoCatalog::MetadataFields fields;
    bool found = false;
    if (!succeeded(catalog->metadataOf(kind, id, &fields, &found))) {
        return;
    }
    if (!found) {
        showError(tr("%1 is no longer in the catalog.").arg(name));
        return;
    }
    unsigned mask = 0;
    if (!pickFields(tr("Sync Metadata"), tr("Copy the metadata of %1 onto the other %n selected tile(s):", nullptr, count).arg(name),
                    tr("Sync"), fields, kSyncFieldsKey, &mask)) {
        return;
    }
    applyMetadataJob(tr("Syncing metadata..."), imageIds, takeIds, fields, mask, tr("Synced the metadata of %1 onto %n tile(s)", nullptr, count).arg(name));
}

void
PhotoLibraryPanel::Implementation::cull(CullField field, int value)
{
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    if (!catalog || (imageIds.empty() && takeIds.empty())) {
        return;
    }
    if (busy()) {
        succeeded(PhotoCatalog::busyError());
        return;
    }
    const QModelIndex current = view->currentIndex();
    std::string error;
    switch (field) {
    case eCullRating:
        error = catalog->setRating(imageIds, takeIds, value);
        break;
    case eCullPick:
        error = catalog->setPick(imageIds, takeIds, value);
        break;
    case eCullLabel:
        error = catalog->setLabel(imageIds, takeIds, static_cast<PhotoColorLabel>(value));
        break;
    }
    if (!error.empty()) {
        showError(fromStd(error));
        return;
    }
    if (autoAdvance->isChecked() && current.isValid() && current.row() + 1 < model->rowCount()) {
        const QModelIndex next = model->index(current.row() + 1);
        view->selectionModel()->setCurrentIndex(next, QItemSelectionModel::ClearAndSelect);
        view->scrollTo(next);
    }
}

void
PhotoLibraryPanel::Implementation::toggleStack(const QModelIndex& index)
{
    if (!index.isValid() || index.data(PhotoLibraryModel::TakeCountRole).toInt() <= 0) {
        return;
    }
    const std::int64_t imageId = index.data(PhotoLibraryModel::ImageIdRole).toLongLong();
    const bool expand = !model->isStackExpanded(imageId);
    const int before = model->rowOfImage(imageId);
    const int topBefore = before >= 0 ? view->visualRect(model->index(before)).top() : 0;
    model->setStackExpanded(imageId, expand);
    // A batched layout restarts from the first row and shrinks the scroll range until it is done,
    // which clamps the scroll position, and making the tile current scrolls to it: both move the
    // tile under the pointer, so the layout runs in one pass and the tile is put back where it was.
    view->setLayoutMode(QListView::SinglePass);
    view->doItemsLayout();
    view->setLayoutMode(QListView::Batched);
    const int row = model->rowOfImage(imageId);
    if (row < 0) {
        return;
    }
    const bool autoScroll = view->hasAutoScroll();
    view->setAutoScroll(false);
    view->selectionModel()->setCurrentIndex(model->index(row), expand ? QItemSelectionModel::NoUpdate : QItemSelectionModel::ClearAndSelect);
    view->setAutoScroll(autoScroll);
    if (before >= 0) {
        QScrollBar* bar = view->verticalScrollBar();
        bar->setValue(bar->value() + view->visualRect(model->index(row)).top() - topBefore);
    }
}

bool
PhotoLibraryPanel::Implementation::handleKey(const QKeyEvent* e)
{
    if (!catalog || (e->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
        return false;
    }
    const int key = e->key();
    if (key >= Qt::Key_0 && key <= Qt::Key_5) {
        cull(eCullRating, key - Qt::Key_0);
    } else if (key >= Qt::Key_6 && key <= Qt::Key_9) {
        cull(eCullLabel, static_cast<int>(PhotoColorLabel::eRed) + (key - Qt::Key_6));
    } else if (key == Qt::Key_P) {
        cull(eCullPick, 1);
    } else if (key == Qt::Key_X) {
        cull(eCullPick, -1);
    } else if (key == Qt::Key_U) {
        cull(eCullPick, 0);
    } else if (key == Qt::Key_Space) {
        toggleStack(view->currentIndex());
    } else {
        return false;
    }

    return true;
}

void
PhotoLibraryPanel::Implementation::publishLoupe(const QString& error)
{
    QStringList sources;
    QVariantList inputs;
    QStringList sizes;
    for (int i = 0; i < loupe->count(); ++i) {
        sources << fromStd(loupe->description(i));
        inputs << loupe->viewerInput(i);
        sizes << QStringLiteral("%1x%2").arg(loupe->outputWidth(i)).arg(loupe->outputHeight(i));
    }
    panel->setProperty("natronPhotoLibraryLoupe", loupe->count());
    panel->setProperty("natronPhotoLibraryLoupeSources", sources);
    panel->setProperty("natronPhotoLibraryLoupeInputs", inputs);
    panel->setProperty("natronPhotoLibraryLoupeSizes", sizes);
    panel->setProperty("natronPhotoLibraryLoupeError", error);
    if (!error.isEmpty()) {
        showMessage(error);
    }
}

void
PhotoLibraryPanel::Implementation::closeLoupe(bool rerender)
{
    loupeTimer->stop();
    loupe->close(rerender);
    publishLoupe(QString());
}

void
PhotoLibraryPanel::Implementation::refreshLoupe()
{
    QModelIndexList indexes = view->selectionModel()->selectedIndexes();
    if (!catalog || indexes.isEmpty()) {
        closeLoupe();

        return;
    }
    std::sort(indexes.begin(), indexes.end(), [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });
    if (indexes.size() > 2) {
        const QModelIndex current = view->currentIndex();
        const QModelIndex shown = view->selectionModel()->isSelected(current) ? current : indexes.front();
        indexes = QModelIndexList { shown };
    }

    std::vector<PhotoLoupe::Source> sources;
    QString error;
    for (const QModelIndex& index : indexes) {
        if (index.data(PhotoLibraryModel::MissingRole).toBool()) {
            error = tr("%1 is missing").arg(index.data(PhotoLibraryModel::FileNameRole).toString());
            continue;
        }
        PhotoLoupe::Source source;
        source.imagePath = index.data(PhotoLibraryModel::PathRole).toString().toStdString();
        TakeName take;
        if (index.data(PhotoLibraryModel::TakeIdRole).toLongLong() >= 0) {
            source.isTake = true;
            if (catalogTakeName(source.imagePath, index.data(PhotoLibraryModel::TakeNameRole).toString().toStdString(), index.data(PhotoLibraryModel::TakeVersionRole).toInt(), &take)) {
                source.takeFile = take.format();
            }
        } else if (index.data(PhotoLibraryModel::TakeCountRole).toInt() > 0) {
            std::vector<PhotoCatalog::TakeRow> takes;
            const std::string takesError = catalog->takesOfImage(index.data(PhotoLibraryModel::ImageIdRole).toLongLong(), &takes);
            if (takesError == PhotoCatalog::busyError()) {
                // Showing the raw image instead would flash the wrong picture; ask again once the import lets go.
                loupeTimer->start();

                return;
            }
            if (takesError.empty()) {
                const PhotoCatalog::TakeRow* chosen = PhotoCatalog::defaultTake(takes);
                if (chosen && catalogTakeName(source.imagePath, chosen->name, chosen->latestVersion, &take)) {
                    source.isTake = true;
                    source.takeFile = take.format();
                }
            }
        }
        sources.push_back(source);
    }
    if (sources.empty()) {
        loupe->close();
        publishLoupe(error);

        return;
    }
    const std::string shownError = loupe->show(sources);
    publishLoupe(shownError.empty() ? error : fromStd(shownError));
}

void
PhotoLibraryPanel::Implementation::showContextMenu(const QPoint& pos)
{
    if (!catalog || !view->selectionModel()->hasSelection()) {
        return;
    }
    QMenu menu(view);
    menu.setObjectName(QStringLiteral("photoLibraryContextMenu"));
    QMenu* rating = menu.addMenu(tr("Rating"));
    for (int i = 0; i <= 5; ++i) {
        rating->addAction(i == 0 ? tr("No Rating") : tr("%1 Stars").arg(i), panel, [this, i]() { cull(eCullRating, i); });
    }
    menu.addAction(tr("Pick"), panel, [this]() { cull(eCullPick, 1); });
    menu.addAction(tr("Reject"), panel, [this]() { cull(eCullPick, -1); });
    menu.addAction(tr("Unflag"), panel, [this]() { cull(eCullPick, 0); });
    QMenu* label = menu.addMenu(tr("Colour Label"));
    const char* names[] = { "No Label", "Red", "Yellow", "Green", "Blue", "Purple" };
    for (int i = 0; i <= static_cast<int>(PhotoColorLabel::ePurple); ++i) {
        label->addAction(tr(names[i]), panel, [this, i]() { cull(eCullLabel, i); });
    }
    const QModelIndex under = view->indexAt(pos);
    if (under.isValid() && under.data(PhotoLibraryModel::TakeCountRole).toInt() > 0) {
        menu.addSeparator();
        const bool expanded = model->isStackExpanded(under.data(PhotoLibraryModel::ImageIdRole).toLongLong());
        menu.addAction(expanded ? tr("Collapse Takes") : tr("Expand Takes"), panel, [this, under]() { toggleStack(under); });
    }
    menu.addSeparator();
    menu.addAction(tr("Copy Metadata"), panel, [this]() { copyMetadata(); });
    menu.addAction(tr("Paste Metadata..."), panel, [this]() { pasteMetadata(); })->setEnabled(metadataCopied);
    menu.addAction(tr("Sync Metadata..."), panel, [this]() { syncMetadata(); })->setEnabled(view->selectionModel()->selectedIndexes().size() > 1);
    menu.addSeparator();
    menu.addAction(tr("Export..."), panel, [this]() { exportSelection(); })->setEnabled(!busy());
    menu.addSeparator();
    menu.addAction(tr("Open Take"), panel, [this]() { openTileTake(); })->setEnabled(!busy());
    menu.addAction(tr("New Take..."), panel, [this]() { newTileTake(); })->setEnabled(!busy());
    menu.addSeparator();
    menu.addAction(withShortcut(tr("Copy Develop"), kCopyDevelopKey), panel, [this]() { copyDevelop(); })->setEnabled(!busy());
    menu.addAction(withShortcut(tr("Paste Develop"), kPasteDevelopKey), panel, [this]() { pasteDevelop(); })->setEnabled(!busy() && !copiedDevelop.empty());
    menu.addAction(tr("Undo Paste Develop"), panel, [this]() { undoPasteDevelop(); })->setEnabled(!busy() && lastPaste != nullptr);
    menu.addSeparator();
    QMenu* addTo = menu.addMenu(tr("Add to Collection"));
    addTo->setObjectName(QStringLiteral("photoLibraryAddToCollectionMenu"));
    for (const auto& entry : collectionsOfKind(PhotoCatalog::CollectionKind::eManual)) {
        const std::int64_t id = entry.second;
        addTo->addAction(entry.first, panel, [this, id]() { changeMembers(id, true, selectedImageIds()); });
    }
    addTo->menuAction()->setEnabled(!addTo->isEmpty());
    const PhotoCatalog::QueryScope& scope = model->scope();
    const PhotoCatalog::CollectionRow* shown = scope.kind == PhotoCatalog::QueryScope::Kind::eCollection ? collectionRow(scope.id) : nullptr;
    if (shown && shown->kind == PhotoCatalog::CollectionKind::eManual) {
        const std::int64_t id = shown->id;
        menu.addAction(tr("Remove from %1").arg(fromStd(shown->name)), panel, [this, id]() { changeMembers(id, false, selectedImageIds()); });
    }
    menu.exec(view->viewport()->mapToGlobal(pos));
}

void
PhotoLibraryPanel::Implementation::runSidecar(bool write)
{
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    if (!catalog || busy() || (imageIds.empty() && takeIds.empty())) {
        return;
    }
    if (!write && QMessageBox::question(panel, tr("Read Metadata from File"), tr("Replace the catalog's rating, pick, label and keywords of the %1 selected tiles with those in their sidecar files?").arg(imageIds.size() + takeIds.size())) != QMessageBox::Yes) {
        return;
    }
    PhotoCatalog* target = catalog.get();
    const PhotoCatalog::SidecarTransfer transfer = write ? PhotoCatalog::SidecarTransfer::eSaveToFile : PhotoCatalog::SidecarTransfer::eReadFromFile;
    startJob(write ? tr("Saving metadata to files...") : tr("Reading metadata from files..."), true,
             [target, transfer, write, imageIds, takeIds](const std::shared_ptr<JobShared>& job, PhotoCatalog::ImportLease& lease) {
                 PhotoCatalog::SidecarProgress progress;
                 progress.cancel = &job->cancel;
                 progress.step = [job](std::size_t done, std::size_t total) {
                     std::lock_guard<std::mutex> lock(job->mutex);
                     job->done = done;
                     job->total = total;
                 };
                 PhotoCatalog::SidecarResult images;
                 PhotoCatalog::SidecarResult takes;
                 JobResult out;
                 out.error = fromStd(target->transferSidecars(transfer, imageIds, takeIds, &images, &takes, lease, progress));
                 const std::size_t succeeded = images.succeeded.size() + takes.succeeded.size();
                 const std::size_t failed = images.failures.size() + takes.failures.size();
                 out.summary = write ? tr("Saved metadata for %1 of the selected tiles").arg(succeeded) : tr("Read metadata for %1 of the selected tiles").arg(succeeded);
                 if (failed) {
                     const std::string& first = images.failures.empty() ? takes.failures.front().second : images.failures.front().second;
                     out.summary += tr(", %1 failed: %2").arg(failed).arg(fromStd(first));
                 }
                 if (job->cancel.load()) {
                     out.summary += tr(" (stopped)");
                 }

                 return out;
             });
}

bool
PhotoLibraryPanel::Implementation::isDevelopKey(const QKeyEvent* e)
{
    return (e->modifiers() & ~Qt::KeypadModifier) == (Qt::ControlModifier | Qt::ShiftModifier) && (e->key() == Qt::Key_C || e->key() == Qt::Key_V);
}

void
PhotoLibraryPanel::Implementation::copyDevelop()
{
    if (catalog && !busy()) {
        // A catalog read on this thread is refused while the pane's queued edits hold the catalog.
        metadata->whenWritten([this]() { copyWrittenDevelop(); });
    }
}

void
PhotoLibraryPanel::Implementation::copyWrittenDevelop()
{
    PhotoCatalog::ItemKind kind = PhotoCatalog::ItemKind::eImage;
    std::int64_t id = 0;
    QString name;
    if (!catalog || busy() || !sourceTile(&kind, &id, &name)) {
        return;
    }
    TakeName latest;
    bool found = false;
    if (!takeOfTile(kind, id, &latest, &found)) {
        return;
    }
    if (!found && (kind == PhotoCatalog::ItemKind::eImage)) {
        std::string imagePath;
        if (!succeeded(catalog->imagePath(id, &imagePath))) {
            return;
        }
        const std::string templatePath = appPTR->getCurrentSettings()->getPhotoDefaultTemplate();
        QString templateName = tr("Built-in Take");
        if (!templatePath.empty()) {
            templateName = QFileInfo(fromStd(templatePath)).fileName();
            for (const PhotoTemplate& t : listPhotoTemplates()) {
                if (t.path == templatePath) {
                    templateName = fromStd(t.name);
                    break;
                }
            }
        }
        std::string file;
        const std::string error = writeDefaultDevelop(imagePath, templatePath, &file);
        if (!error.empty()) {
            showMessage(tr("Cannot copy the default develop of %1: %2").arg(name, fromStd(error)));
            return;
        }
        dropCopiedDevelop();
        copiedDevelop = file;
        copiedDevelopImage = imagePath;
        copiedDevelopFrom = name;
        panel->setProperty("natronPhotoLibraryCopiedDevelop", fromStd(file));
        showMessage(tr("Copied the default develop (%1)").arg(templateName));
        updateState();
        return;
    }
    std::string file;
    if (found && QFileInfo::exists(fromStd(latest.format()))) {
        file = latest.format();
    }
    if (file.empty()) {
        showMessage(tr("%1 has no develop to copy.").arg(name));
        return;
    }
    dropCopiedDevelop();
    copiedDevelop = file;
    copiedDevelopFrom = name;
    panel->setProperty("natronPhotoLibraryCopiedDevelop", fromStd(file));
    showMessage(tr("Copied the develop of %1").arg(name));
    updateState();
}

void
PhotoLibraryPanel::Implementation::dropCopiedDevelop()
{
    if (!copiedDevelopImage.empty() && !copiedDevelop.empty()) {
        QFile::remove(fromStd(copiedDevelop));
    }
    copiedDevelop.clear();
    copiedDevelopImage.clear();
    copiedDevelopFrom.clear();
}

bool
PhotoLibraryPanel::Implementation::takeOfTile(PhotoCatalog::ItemKind kind, std::int64_t id, TakeName* take, bool* found)
{
    *found = false;
    std::vector<PhotoCatalog::TakeRow> rows;
    if (kind == PhotoCatalog::ItemKind::eTake) {
        if (!succeeded(catalog->takeRows(std::vector<std::int64_t>(1, id), &rows))) {
            return false;
        }
    } else if (!succeeded(catalog->takesOfImage(id, &rows))) {
        return false;
    }
    const PhotoCatalog::TakeRow* row = kind == PhotoCatalog::ItemKind::eTake ? (rows.empty() ? nullptr : &rows.front()) : PhotoCatalog::defaultTake(rows);
    if (!row) {
        return true;
    }
    std::string imagePath;
    if (!succeeded(catalog->imagePath(row->imageId, &imagePath))) {
        return false;
    }
    *found = !imagePath.empty() && catalogTakeName(imagePath, row->name, row->latestVersion, take);

    return true;
}

void
PhotoLibraryPanel::Implementation::openTileTake()
{
    openTakeOfTile(currentTile());
}

void
PhotoLibraryPanel::Implementation::openTakeOfTile(const QModelIndex& index)
{
    PhotoCatalog::ItemKind kind = PhotoCatalog::ItemKind::eImage;
    std::int64_t id = 0;
    QString name;
    if (!catalog || !tileAt(index, &kind, &id, &name)) {
        return;
    }
    if (busy()) {
        succeeded(PhotoCatalog::busyError());
        return;
    }
    // Pane edits still on their way hold the catalog, so the take's row would be refused.
    const std::weak_ptr<PhotoCatalog> origin = catalog;
    metadata->whenWritten([this, origin, kind, id, name]() {
        if (!catalog || catalog != origin.lock()) {
            showMessage(tr("The catalog changed before %1 could be opened.").arg(name));
            return;
        }
        openWrittenTileTake(kind, id, name);
    });
}

void
PhotoLibraryPanel::Implementation::openWrittenTileTake(PhotoCatalog::ItemKind kind, std::int64_t id, const QString& name)
{
    if (busy()) {
        succeeded(PhotoCatalog::busyError());
        return;
    }
    TakeName take;
    bool found = false;
    if (!takeOfTile(kind, id, &take, &found)) {
        return;
    }
    if (found) {
        openTakeFile(take);
    } else if (kind == PhotoCatalog::ItemKind::eImage) {
        createWrittenTake(id, std::string(), appPTR->getCurrentSettings()->getPhotoDefaultTemplate());
    } else {
        showMessage(tr("The take file of %1 cannot be found.").arg(name));
    }
}

void
PhotoLibraryPanel::Implementation::newTileTake()
{
    const QModelIndex index = currentTile();
    if (!catalog || !index.isValid()) {
        return;
    }
    if (busy()) {
        succeeded(PhotoCatalog::busyError());
        return;
    }
    const std::int64_t imageId = index.data(PhotoLibraryModel::ImageIdRole).toLongLong();
    QDialog dialog(panel);
    dialog.setObjectName(QStringLiteral("PhotoNewTakeDialog"));
    dialog.setWindowTitle(tr("New Take"));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QLabel* label = new QLabel(tr("Take name for %1 (letters, digits, _ and -; empty for the main take):").arg(index.data(PhotoLibraryModel::FileNameRole).toString()), &dialog);
    label->setWordWrap(true);
    layout->addWidget(label);
    QLineEdit* name = new QLineEdit(&dialog);
    name->setObjectName(QStringLiteral("PhotoNewTakeName"));
    layout->addWidget(name);
    QFormLayout* form = new QFormLayout();
    QComboBox* startFrom = new QComboBox(&dialog);
    startFrom->setObjectName(QStringLiteral("PhotoNewTakeTemplate"));
    startFrom->addItem(tr("Built-in Take"), QString());
    startFrom->setItemData(0, tr("Camera raw files get the Develop RAW chain and a bake Write; other images are read as they are."), Qt::ToolTipRole);
    photoTemplatesFolder();
    appPTR->getCurrentSettings()->refreshPhotoTemplates();
    const std::string preferred = appPTR->getCurrentSettings()->getPhotoDefaultTemplate();
    for (const PhotoTemplate& t : listPhotoTemplates()) {
        startFrom->addItem(fromStd(t.name), fromStd(t.path));
        startFrom->setItemData(startFrom->count() - 1, fromStd(t.path), Qt::ToolTipRole);
        if (!preferred.empty() && t.path == preferred) {
            startFrom->setCurrentIndex(startFrom->count() - 1);
        }
    }
    startFrom->setToolTip(tr("The project the take starts from: the built-in take, or one saved in %1. Photo Default Template in the "
                             "Preferences picks the one preselected here.")
                              .arg(fromStd(photoTemplatesFolder())));
    form->addRow(tr("Start From:"), startFrom);
    layout->addLayout(form);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    name->setFocus();
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const std::string takeName = name->text().trimmed().toStdString();
    const std::string templatePath = startFrom->currentData().toString().toStdString();
    // The image id only means something in the catalog it was read from, which can be swapped
    // out while pane edits are still being written.
    const std::weak_ptr<PhotoCatalog> origin = catalog;
    metadata->whenWritten([this, origin, imageId, takeName, templatePath]() {
        if (!catalog || catalog != origin.lock()) {
            showMessage(tr("The catalog changed before the take was made; no take was created."));
            return;
        }
        createWrittenTake(imageId, takeName, templatePath);
    });
}

void
PhotoLibraryPanel::Implementation::createWrittenTake(std::int64_t imageId, const std::string& takeName, const std::string& templatePath)
{
    if (busy()) {
        succeeded(PhotoCatalog::busyError());
        return;
    }
    TakeName created;
    if (!succeeded(createTake(*catalog, imageId, takeName, templatePath, &created))) {
        return;
    }
    openTakeFile(created);
}

void
PhotoLibraryPanel::Implementation::openTakeFile(const TakeName& take)
{
    const GuiAppInstancePtr app = gui->getApp();
    if (!app) {
        return;
    }
    // The loupe's nodes live in the project the take replaces.
    closeLoupe();
    AppInstancePtr opened;
    const std::string error = openTake(app, take, &opened);
    if (error == openTakeCancelled()) {
        loupeTimer->start();
        return;
    }
    if (!succeeded(error)) {
        loupeTimer->start();
        return;
    }
    const GuiAppInstancePtr openedGui = std::dynamic_pointer_cast<GuiAppInstance>(opened);
    if (Gui* window = openedGui ? openedGui->getGui() : nullptr) {
        window->updateTakeUi();
    }
    showMessage(tr("Opened %1").arg(QFileInfo(fromStd(take.format())).fileName()));
}

void
PhotoLibraryPanel::Implementation::pasteDevelop()
{
    if (!catalog || busy() || copiedDevelop.empty()) {
        return;
    }
    std::vector<std::int64_t> imageIds;
    std::vector<std::int64_t> takeIds;
    selection(&imageIds, &takeIds);
    std::vector<PasteDevelopTarget> targets;
    for (std::int64_t imageId : imageIds) {
        PasteDevelopTarget target;
        target.imageId = imageId;
        targets.push_back(target);
    }
    for (std::int64_t takeId : takeIds) {
        PasteDevelopTarget target;
        target.takeId = takeId;
        targets.push_back(target);
    }
    if (targets.empty()) {
        return;
    }
    // Counted as a waiting job from here until the files are written, so the pane stays locked
    // and no other job or paste starts meanwhile.
    ++waitingJobs;
    showMessage(tr("Pasting the develop of %1").arg(copiedDevelopFrom));
    updateState();
    metadata->whenWritten([this, targets]() { startPaste(targets); });
}

void
PhotoLibraryPanel::Implementation::startPaste(const std::vector<PasteDevelopTarget>& targets)
{
    if (!catalog) {
        --waitingJobs;
        updateState();
        return;
    }
    paste.reset(new PhotoDevelopPaste(*catalog, copiedDevelop, targets, copiedDevelopImage));
    if (!paste->error().empty()) {
        const QString error = fromStd(paste->error());
        paste.reset();
        --waitingJobs;
        showMessage(error);
        updateState();
        return;
    }
    pasteStopped = false;
    progress->setRange(0, paste->count());
    progress->setValue(0);
    progress->setVisible(true);
    cancel->setEnabled(true);
    cancel->setVisible(true);
    QTimer::singleShot(0, panel, [this]() { stepPaste(); });
}

void
PhotoLibraryPanel::Implementation::stepPaste()
{
    if (!paste) {
        return;
    }
    if (pasteStopped || !paste->step()) {
        finishPaste();
        return;
    }
    progress->setValue(paste->done());
    showMessage(tr("Pasting the develop of %1: %2 of %3").arg(copiedDevelopFrom).arg(paste->done()).arg(paste->count()));
    QTimer::singleShot(0, panel, [this]() { stepPaste(); });
}

namespace {
QString
pasteReport(const PasteDevelopBatch& batch, const QString& stopped, QStringList* notes)
{
    if (!stopped.isEmpty()) {
        notes->push_back(stopped);
    }
    QStringList open;
    for (const PasteDevelopBatch::Version& version : batch.versions) {
        if (version.open) {
            open.push_back(fromStd(version.label));
        }
    }
    for (const std::string& skipped : batch.skipped) {
        notes->push_back(fromStd(skipped));
    }
    if (!open.isEmpty()) {
        notes->push_back(PhotoLibraryPanel::tr("%1: open in a window, which still shows the version it opened; reopen the take to see the paste").arg(open.join(QStringLiteral(", "))));
    }
    QString text = PhotoLibraryPanel::tr("Pasted the develop onto %1 tiles").arg(batch.versions.size());
    if (!notes->isEmpty()) {
        text += QStringLiteral(". ") + notes->join(QStringLiteral(". "));
    }

    return text;
}
} // namespace

void
PhotoLibraryPanel::Implementation::finishPaste()
{
    std::shared_ptr<PasteDevelopBatch> batch = std::make_shared<PasteDevelopBatch>(paste->batch());
    QString stopped;
    if (!paste->error().empty()) {
        stopped = fromStd(paste->error());
    } else if (pasteStopped && paste->done() < paste->count()) {
        stopped = tr("Stopped after %1 of %2 tiles").arg(paste->done()).arg(paste->count());
    }
    paste.reset();
    pasteStopped = false;
    std::shared_ptr<PhotoCatalog> target = catalog;
    progress->setVisible(false);
    cancel->setVisible(false);
    --waitingJobs;
    QStringList notes;
    const QString summary = pasteReport(*batch, stopped, &notes);
    panel->setProperty("natronPhotoLibraryPasteReport", notes);
    if (batch->versions.empty()) {
        message.clear();
        showMessage(summary);
        updateState();
        return;
    }
    lastPaste = batch;
    runQueuedJob(tr("Recording the pasted develop"), [target, batch, summary]() {
        JobResult out;
        out.error = fromStd(recordPaste(*target, *batch));
        out.summary = summary;
        out.errorOnStatusLine = true;

        return out;
    });
}

void
PhotoLibraryPanel::Implementation::undoPasteDevelop()
{
    if (!catalog || busy() || !lastPaste) {
        return;
    }
    std::shared_ptr<PasteDevelopBatch> batch = lastPaste;
    lastPaste.reset();
    std::shared_ptr<PhotoCatalog> target = catalog;
    startQueuedJob(tr("Undoing the pasted develop"), [target, batch]() {
        std::vector<std::string> problems;
        JobResult out;
        out.errorOnStatusLine = true;
        out.error = fromStd(undoPaste(*target, *batch, &problems));
        out.summary = PhotoLibraryPanel::tr("Undid the pasted develop");
        for (const std::string& problem : problems) {
            out.summary += QStringLiteral(". ") + fromStd(problem);
        }

        return out;
    });
}

void
PhotoLibraryPanel::Implementation::startJob(const QString& label, bool cancellable, const JobWork& work, bool stopsBackground)
{
    // The job must see the edits the metadata pane has queued, and must not be overwritten by
    // them afterwards; the pane is locked meanwhile, so none join the queue.
    ++waitingJobs;
    showMessage(label);
    updateState();
    metadata->whenWritten([this, label, cancellable, work, stopsBackground]() {
        --waitingJobs;
        runJob(label, cancellable, work, stopsBackground);
    });
}

void
PhotoLibraryPanel::Implementation::runJob(const QString& label, bool cancellable, const JobWork& work, bool stopsBackground)
{
    // Reserved here, before the worker is queued, so a GUI-thread catalog call cannot slip in first.
    std::shared_ptr<PhotoCatalog::ImportLease> lease = std::make_shared<PhotoCatalog::ImportLease>(*catalog);
    if (!lease->ok()) {
        showError(fromStd(PhotoCatalog::busyError()));
        updateState();

        return;
    }
    if (stopsBackground) {
        model->stopBackgroundScan();
    }
    launchJob(label, cancellable, [work, lease](const std::shared_ptr<JobShared>& job) {
        const JobResult result = work(job, *lease);
        lease->release();

        return result;
    });
}

void
PhotoLibraryPanel::Implementation::startQueuedJob(const QString& label, const QueuedWork& work)
{
    ++waitingJobs;
    showMessage(label);
    updateState();
    metadata->whenWritten([this, label, work]() {
        --waitingJobs;
        runQueuedJob(label, work);
    });
}

void
PhotoLibraryPanel::Implementation::runQueuedJob(const QString& label, const QueuedWork& work)
{
    launchJob(label, false, [work](const std::shared_ptr<JobShared>&) { return work(); });
}

void
PhotoLibraryPanel::Implementation::launchJob(const QString& label, bool cancellable, const std::function<JobResult(const std::shared_ptr<JobShared>&)>& work)
{
    shared = std::make_shared<JobShared>();
    shared->text = label;
    progress->setRange(0, 0);
    progress->setVisible(true);
    cancel->setEnabled(true);
    cancel->setVisible(cancellable);
    showMessage(label);
    std::shared_ptr<JobShared> job = shared;
    watcher->setFuture(QtConcurrent::run([work, job]() { return work(job); }));
    pollTimer->start();
    updateState();
}

void
PhotoLibraryPanel::Implementation::pollJob()
{
    if (!shared) {
        return;
    }
    std::lock_guard<std::mutex> lock(shared->mutex);
    if (shared->total > 0) {
        progress->setRange(0, static_cast<int>(shared->total));
        progress->setValue(static_cast<int>(shared->done));
    }
}

void
PhotoLibraryPanel::Implementation::finishJob()
{
    pollTimer->stop();
    progress->setVisible(false);
    cancel->setVisible(false);
    const JobResult result = watcher->result();
    shared.reset();
    message.clear();
    model->refresh();
    rebuildFolders();
    refreshSidebar();
    metadata->refresh();
    if (result.error.isEmpty()) {
        showMessage(result.summary);
    } else if (result.errorOnStatusLine) {
        showMessage(result.error);
    } else {
        showError(result.error);
    }
    updateState();
}

PhotoLibraryPanel::PhotoLibraryPanel(Gui* gui)
    : QWidget(gui)
    , PanelWidget(this, gui)
    , _imp(new Implementation(this, gui))
{
    setObjectName(QStringLiteral("photoLibraryPanel"));
    setMinimumWidth(320);
    _imp->buildUi();
    _imp->updateState();

    QTimer::singleShot(0, this, [this]() {
        const QString last = QSettings().value(QString::fromUtf8(kLastKey)).toString();
        if (!_imp->catalog && !last.isEmpty() && QFileInfo::exists(last)) {
            openCatalogFile(last, false);
        }
    });
}

void
PhotoLibraryPanel::closeLoupe(bool rerender)
{
    if (_imp->loupe->isOpen()) {
        _imp->closeLoupe(rerender);
    }
}

void
PhotoLibraryPanel::notifyGuiClosing()
{
    closeLoupe(false);
    _imp->dropCopiedDevelop();
}

PhotoLibraryPanel::~PhotoLibraryPanel()
{
    QObject::disconnect(_imp->model, &PhotoLibraryModel::thumbnailWorkChanged, this, nullptr);
    _imp->endThumbnailTask();
    _imp->loupe->close(false);
    _imp->exportQueue->cancelAll();
    if (_imp->shared) {
        _imp->shared->cancel.store(true);
    }
    _imp->watcher->disconnect();
    _imp->watcher->waitForFinished();
    _imp->subscribeTo(nullptr);
    _imp->stopSidebar();
    _imp->metadata->setCatalog(nullptr);
    _imp->model->setCatalog(nullptr);
    _imp->releaseAppCatalog();
    if (_imp->paste && _imp->catalog) {
        // Without their rows the versions already written would show only after a rescan.
        const std::string error = recordPaste(*_imp->catalog, _imp->paste->batch());
        if (!error.empty()) {
            qDebug() << "Photo Library: cannot record the pasted develop:" << QString::fromStdString(error);
        }
        _imp->paste.reset();
    }
    _imp->dropCopiedDevelop();
}

PhotoCatalog*
PhotoLibraryPanel::getCatalog() const
{
    return _imp->catalog.get();
}

PhotoLibraryModel*
PhotoLibraryPanel::getModel() const
{
    return _imp->model;
}

bool
PhotoLibraryPanel::isBusy() const
{
    return _imp->busy();
}

std::string
PhotoLibraryPanel::openCatalogFile(const QString& path, bool create)
{
    if (_imp->busy()) {
        return PhotoCatalog::busyError();
    }
    std::shared_ptr<PhotoCatalog> next = std::make_shared<PhotoCatalog>();
    const std::string error = create ? next->create(path.toStdString()) : next->open(path.toStdString());
    if (!error.empty()) {
        return error;
    }
    _imp->closeLoupe();
    _imp->subscribeTo(nullptr);
    _imp->stopSidebar();
    _imp->metadata->setCatalog(nullptr);
    _imp->model->setCatalog(nullptr);
    _imp->releaseAppCatalog();
    _imp->catalog = std::move(next);
    if (const GuiAppInstancePtr app = _imp->gui->getApp()) {
        app->setPhotoCatalog(_imp->catalog);
        _imp->catalogApp = app;
    }
    // The batch's image ids name other images in this catalog.
    _imp->lastPaste.reset();
    _imp->selectedFolder = 0;
    _imp->message.clear();
    _imp->filterBar->setFilter(PhotoFilter());
    _imp->model->setFolderFilter(0, true);
    _imp->model->setCatalog(_imp->catalog.get());
    _imp->metadata->setCatalog(_imp->catalog);
    _imp->subscribeTo(_imp->catalog.get());
    _imp->rebuildFolders();
    _imp->refreshSidebar();
    _imp->rememberCatalog(path);
    _imp->updateState();

    return std::string();
}

void
PhotoLibraryPanel::newCatalog()
{
    QString path;
    if (_imp->busy() || !_imp->askCatalogPath(true, &path)) {
        return;
    }
    const std::string error = openCatalogFile(path, true);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    _imp->gui->ensurePhotoLibraryVisible();
}

void
PhotoLibraryPanel::openCatalog()
{
    QString path;
    if (_imp->busy() || !_imp->askCatalogPath(false, &path)) {
        return;
    }
    const std::string error = openCatalogFile(path, false);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    _imp->gui->ensurePhotoLibraryVisible();
}

void
PhotoLibraryPanel::importPhotos()
{
    if (!_imp->catalog || _imp->busy()) {
        return;
    }
    PhotoImportDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const PhotoImportOptions options = dialog.options();
    PhotoCatalog* catalog = _imp->catalog.get();
    _imp->startJob(tr("Importing photos..."), true, [catalog, options](const std::shared_ptr<JobShared>& shared, PhotoCatalog::ImportLease&) {
        PhotoImport importer(*catalog, options);
        const PhotoImportResult result = importer.runLeased([&shared](const PhotoImportProgress& progress) {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->done = progress.done;
            shared->total = progress.total;

            return !shared->cancel.load();
        });
        JobResult out;
        out.error = fromStd(result.error);
        out.summary = importSummary(result);

        return out; }, true);
}

void
PhotoLibraryPanel::rescan()
{
    if (!_imp->catalog || _imp->busy()) {
        return;
    }
    std::vector<PhotoCatalog::FolderRow> rows;
    std::string error = _imp->catalog->listFolders(&rows);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    std::vector<std::string> roots;
    for (const PhotoCatalog::FolderRow& row : rows) {
        if (_imp->selectedFolder != 0 ? row.id == _imp->selectedFolder : row.parentId == 0) {
            roots.push_back(row.path);
        }
    }
    PhotoCatalog* catalog = _imp->catalog.get();
    _imp->startJob(tr("Rescanning..."), false, [catalog, roots](const std::shared_ptr<JobShared>&, PhotoCatalog::ImportLease& lease) {
        PhotoCatalog::RescanResult result;
        JobResult out;
        out.error = fromStd(catalog->rescan(roots, &result, lease));
        out.summary = QObject::tr("Rescan: %1 added, %2 missing, %3 restored, %4 with a newer sidecar")
                          .arg(result.added)
                          .arg(result.markedMissing)
                          .arg(result.restored)
                          .arg(result.sidecarNewer);
        if (!result.problems.empty()) {
            out.summary += QObject::tr(", %1 problems").arg(result.problems.size());
        }

        return out; }, true);
}

void
PhotoLibraryPanel::findMissingFolder()
{
    if (!_imp->catalog || _imp->busy() || _imp->selectedFolder == 0) {
        return;
    }
    std::vector<PhotoCatalog::FolderRow> rows;
    std::string error = _imp->catalog->listFolders(&rows);
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    std::string oldPath;
    for (const PhotoCatalog::FolderRow& row : rows) {
        if (row.id == _imp->selectedFolder) {
            oldPath = row.path;
        }
    }
    if (oldPath.empty()) {
        return;
    }
    QFileDialog dialog(this, tr("New Location of %1").arg(fromStd(oldPath)));
    dialog.setObjectName(QStringLiteral("PhotoFolderDialog"));
    dialog.setOption(QFileDialog::DontUseNativeDialog, true);
    dialog.setOption(QFileDialog::ShowDirsOnly, true);
    dialog.setFileMode(QFileDialog::Directory);
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) {
        return;
    }
    error = _imp->catalog->relocateFolder(oldPath, dialog.selectedFiles().front().toStdString());
    if (!error.empty()) {
        _imp->showError(fromStd(error));

        return;
    }
    _imp->model->refresh();
    _imp->rebuildFolders();
    _imp->metadata->refresh();
    _imp->showMessage(tr("Folder relocated"));
}

void
PhotoLibraryPanel::saveMetadataToFile()
{
    _imp->runSidecar(true);
}

void
PhotoLibraryPanel::readMetadataFromFile()
{
    _imp->runSidecar(false);
}

void
PhotoLibraryPanel::copyMetadata()
{
    _imp->copyMetadata();
}

void
PhotoLibraryPanel::pasteMetadata()
{
    _imp->pasteMetadata();
}

void
PhotoLibraryPanel::syncMetadata()
{
    _imp->syncMetadata();
}

void
PhotoLibraryPanel::copyDevelop()
{
    _imp->copyDevelop();
}

void
PhotoLibraryPanel::pasteDevelop()
{
    _imp->pasteDevelop();
}

void
PhotoLibraryPanel::undoPasteDevelop()
{
    _imp->undoPasteDevelop();
}

void
PhotoLibraryPanel::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
PhotoLibraryPanel::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
PhotoLibraryPanel::keyPressEvent(QKeyEvent* e)
{
    handleUnCaughtKeyPressEvent(e);
    QWidget::keyPressEvent(e);
}

void
PhotoLibraryPanel::keyReleaseEvent(QKeyEvent* e)
{
    handleUnCaughtKeyUpEvent(e);
    QWidget::keyReleaseEvent(e);
}

bool
PhotoLibraryPanel::eventFilter(QObject* watched, QEvent* e)
{
    if (watched == _imp->view) {
        const QEvent::Type type = e->type();
        if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress) {
            QKeyEvent* key = static_cast<QKeyEvent*>(e);
            if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier && _imp->loupe->isOpen()) {
                if (type == QEvent::KeyPress) {
                    _imp->view->clearSelection();
                    _imp->closeLoupe();
                } else {
                    e->accept();
                }

                return true;
            }
            const bool ours = (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && _imp->catalog
                && ((key->key() >= Qt::Key_0 && key->key() <= Qt::Key_9) || key->key() == Qt::Key_P || key->key() == Qt::Key_X || key->key() == Qt::Key_U || key->key() == Qt::Key_Space);
            if (ours && type == QEvent::ShortcutOverride) {
                e->accept();
                return true;
            }
            if (ours && type == QEvent::KeyPress && !key->isAutoRepeat()) {
                return _imp->handleKey(key);
            }
            if (ours) {
                return true;
            }
            if (_imp->catalog && Implementation::isDevelopKey(key)) {
                if (type == QEvent::ShortcutOverride) {
                    e->accept();
                } else if (!key->isAutoRepeat()) {
                    if (key->key() == Qt::Key_C) {
                        _imp->copyDevelop();
                    } else {
                        _imp->pasteDevelop();
                    }
                }

                return true;
            }
        }
    } else if (watched == _imp->collections->viewport()
               && (e->type() == QEvent::DragEnter || e->type() == QEvent::DragMove || e->type() == QEvent::Drop)) {
        QDropEvent* drop = static_cast<QDropEvent*>(e);
        const bool ours = drop->mimeData() && drop->mimeData()->hasFormat(PhotoLibraryModel::imageIdsMimeType());
        const std::int64_t target = ours && _imp->catalog && !_imp->busy() ? _imp->manualCollectionAt(drop->position().toPoint()) : 0;
        if (e->type() == QEvent::DragEnter && ours) {
            // Accepted on entry whatever lies under the cursor, or no move events follow while it
            // crosses sets and empty space towards a collection.
            drop->acceptProposedAction();
        } else if (target == 0) {
            drop->ignore();
        } else {
            drop->acceptProposedAction();
            if (e->type() == QEvent::Drop) {
                _imp->changeMembers(target, true, PhotoLibraryModel::imageIdsFromMime(drop->mimeData()));
            }
        }

        return true;
    } else if (watched == _imp->view->viewport() && (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonDblClick)) {
        const QMouseEvent* mouse = static_cast<QMouseEvent*>(e);
        if (mouse->button() == Qt::LeftButton) {
            const QModelIndex index = _imp->view->indexAt(mouse->position().toPoint());
            if (index.isValid() && index.data(PhotoLibraryModel::TakeIdRole).toLongLong() < 0 && index.data(PhotoLibraryModel::TakeCountRole).toInt() > 0
                && _imp->delegate->takeBadgeRect(_imp->view->visualRect(index)).contains(mouse->position())) {
                // The press of a double-click already toggled the stack; its second click must
                // neither toggle it back nor reach the view, which would open the take.
                if (e->type() == QEvent::MouseButtonPress) {
                    _imp->toggleStack(index);
                }
                return true;
            }
        }
    }

    return QWidget::eventFilter(watched, e);
}

void
PhotoLibraryPanel::mousePressEvent(QMouseEvent* e)
{
    takeClickFocus();
    QWidget::mousePressEvent(e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_PhotoLibraryPanel.cpp"
